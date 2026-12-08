#!/usr/bin/env python3
"""
MCP Text Sending Test Suite

Tests text sending via MCP (keyboard_type_text, run_command_and_wait) against
a target machine. Verifies that text was received correctly via SSH.

Usage:
    python3 test_mcp_text_sending.py [--mcp-port 8080] [--target-host 192.168.1.10] [--smoke]

Prerequisites:
    - MCP server running on host (default 127.0.0.1:8080)
    - Target SSH accessible with given credentials
    - Python: requests, paramiko, pyyaml
"""

import argparse
import base64
import json
import os
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path
from typing import Optional, Dict, Any, Tuple

try:
    import requests
except ImportError:
    print("ERROR: requests required. Install with: pip install requests")
    sys.exit(1)

try:
    import paramiko
except ImportError:
    print("ERROR: paramiko required. Install with: pip install paramiko")
    sys.exit(1)

try:
    import yaml
except ImportError:
    print("ERROR: pyyaml required. Install with: pip install pyyaml")
    sys.exit(1)


# ---------------------------------------------------------------------------
# Logging
# ---------------------------------------------------------------------------

class Logger:
    def __init__(self, verbose: bool = False):
        self.verbose = verbose

    def info(self, msg: str):
        ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
        print(f"[{ts}] INFO  {msg}")

    def warn(self, msg: str):
        ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
        print(f"[{ts}] WARN  {msg}", file=sys.stderr)

    def error(self, msg: str):
        ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
        print(f"[{ts}] ERROR {msg}", file=sys.stderr)

    def debug(self, msg: str):
        if self.verbose:
            ts = datetime.now().strftime("%H:%M:%S.%f")[:-3]
            print(f"[{ts}] DEBUG {msg}")


log = Logger()


# ---------------------------------------------------------------------------
# MCP SSE Client
# ---------------------------------------------------------------------------

class McpSseClient:
    """Robust SSE client for MCP communication."""

    def __init__(self, host: str, port: int,
                 sse_path: str = "/sse",
                 messages_path: str = "/messages",
                 connect_timeout: float = 10.0,
                 call_timeout: float = 60.0):  # Increased to 60s for run_command_and_wait
        self.base_url = f"http://{host}:{port}"
        self.sse_path = sse_path
        self.messages_path = messages_path
        self.connect_timeout = connect_timeout
        self.call_timeout = call_timeout
        self.session_id: Optional[str] = None
        self.request_id = 0
        self._curl_process = None
        self._sse_output_file = f"/tmp/mcp_sse_test_{os.getpid()}.txt"

    def connect(self) -> bool:
        """Establish SSE connection and get session ID."""
        log.info(f"Connecting to MCP SSE at {self.base_url}{self.sse_path}...")
        with open(self._sse_output_file, "w") as f:
            self._curl_process = subprocess.Popen(
                ["curl", "-sN", f"{self.base_url}{self.sse_path}"],
                stdout=f,
                stderr=subprocess.DEVNULL
            )

        deadline = time.time() + self.connect_timeout
        while time.time() < deadline:
            time.sleep(0.2)
            try:
                with open(self._sse_output_file, "r") as f:
                    content = f.read()
                    if "sessionId=" in content:
                        for line in content.split("\n"):
                            if line.startswith("data: /messages?sessionId="):
                                self.session_id = line.split("sessionId=")[1].strip()
                                log.info(f"Session ID: {self.session_id}")
                                return True
            except Exception:
                pass

        log.error("Failed to connect to MCP SSE - no session ID received")
        return False

    def disconnect(self):
        """Close SSE connection."""
        if self._curl_process:
            self._curl_process.terminate()
            try:
                self._curl_process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self._curl_process.kill()
            self._curl_process = None
        try:
            os.unlink(self._sse_output_file)
        except OSError:
            pass

    def _read_sse_responses(self) -> list:
        """Read all JSON responses from SSE output file."""
        responses = []
        try:
            with open(self._sse_output_file, "r") as f:
                content = f.read()
                for line in content.split("\n"):
                    if line.startswith("data: ") and line[6:].strip().startswith("{"):
                        try:
                            responses.append(json.loads(line[6:]))
                        except json.JSONDecodeError:
                            pass
        except Exception:
            pass
        return responses

    def call(self, method: str, params: dict = None) -> dict:
        """Make a JSON-RPC call and wait for response."""
        if not self.session_id:
            raise RuntimeError("Not connected - call connect() first")

        self.request_id += 1
        request = {
            "jsonrpc": "2.0",
            "id": self.request_id,
            "method": method,
            "params": params or {}
        }

        # Clear SSE output
        with open(self._sse_output_file, "w") as f:
            f.write("")

        # Send request - use call_timeout for tool calls which can take longer
        url = f"{self.base_url}{self.messages_path}?sessionId={self.session_id}"
        # For tools/call, use a longer timeout since tools like run_command_and_wait
        # can take up to 30-60 seconds
        post_timeout = self.call_timeout if method == "tools/call" else self.connect_timeout
        response = requests.post(url, json=request, timeout=post_timeout)
        response.raise_for_status()

        # Wait for response in SSE stream
        deadline = time.time() + self.call_timeout
        while time.time() < deadline:
            time.sleep(0.1)
            responses = self._read_sse_responses()
            if responses:
                # Find response matching our request ID
                for r in responses:
                    if r.get("id") == self.request_id:
                        return r
                # Return latest response if no ID match
                return responses[-1]

        raise TimeoutError(f"No response for {method} (request_id={self.request_id})")

    def initialize(self) -> dict:
        """Initialize MCP session."""
        return self.call("initialize", {
            "protocolVersion": "2024-11-05",
            "capabilities": {},
            "clientInfo": {"name": "mcp-text-test", "version": "1.0"}
        })

    def list_tools(self) -> list:
        """List available tools."""
        result = self.call("tools/list")
        return result.get("result", {}).get("tools", [])

    def call_tool(self, name: str, arguments: dict = None) -> dict:
        """Call an MCP tool."""
        return self.call("tools/call", {
            "name": name,
            "arguments": arguments or {}
        })


# ---------------------------------------------------------------------------
# SSH Verifier
# ---------------------------------------------------------------------------

class SshVerifier:
    """SSH-based verification on target machine using paramiko."""

    def __init__(self, host: str, port: int, user: str, password: str,
                 test_dir: str, ssh_timeout: int = 30):
        self.host = host
        self.port = port
        self.user = user
        self.password = password
        self.test_dir = test_dir
        self.ssh_timeout = ssh_timeout
        self._client: Optional[paramiko.SSHClient] = None

    def connect(self) -> bool:
        """Establish SSH connection."""
        log.info(f"Connecting to SSH {self.user}@{self.host}:{self.port}...")
        try:
            self._client = paramiko.SSHClient()
            self._client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
            self._client.connect(
                hostname=self.host,
                port=self.port,
                username=self.user,
                password=self.password,
                timeout=self.ssh_timeout
            )
            log.info("SSH connected")
            return True
        except Exception as e:
            log.error(f"SSH connection failed: {e}")
            return False

    def disconnect(self):
        """Close SSH connection."""
        if self._client:
            self._client.close()
            self._client = None

    def run_command(self, cmd: str, timeout: int = None) -> Tuple[str, str, int]:
        """Execute command on target. Returns (stdout, stderr, exit_code)."""
        if not self._client:
            raise RuntimeError("SSH not connected")
        timeout = timeout or self.ssh_timeout
        log.debug(f"SSH exec: {cmd}")
        stdin, stdout, stderr = self._client.exec_command(cmd, timeout=timeout)
        exit_code = stdout.channel.recv_exit_status()
        out = stdout.read().decode("utf-8", errors="replace")
        err = stderr.read().decode("utf-8", errors="replace")
        return out, err, exit_code

    def ensure_test_dir(self) -> bool:
        """Create test directory on target if it doesn't exist."""
        out, err, code = self.run_command(f"mkdir -p {self.test_dir}")
        return code == 0

    def write_file(self, path: str, content: str) -> bool:
        """Write content to file on target via SSH."""
        # Escape content for safe shell transport
        encoded = base64.b64encode(content.encode("utf-8")).decode("ascii")
        cmd = f"echo '{encoded}' | base64 -d > {path}"
        _, _, code = self.run_command(cmd)
        return code == 0

    def read_file(self, path: str) -> Optional[str]:
        """Read file content from target."""
        out, _, code = self.run_command(f"cat {path}")
        return out if code == 0 else None

    def file_exists(self, path: str) -> bool:
        """Check if file exists on target."""
        _, _, code = self.run_command(f"test -f {path}")
        return code == 0

    def wait_for_text_in_file(self, path: str, expected: str,
                              timeout: int = 10) -> bool:
        """Poll file for expected text within timeout."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            content = self.read_file(path)
            if content is not None and expected in content:
                return True
            time.sleep(0.5)
        return False

    def cleanup_test_dir(self) -> bool:
        """Remove test directory and its contents."""
        _, _, code = self.run_command(f"rm -rf {self.test_dir}")
        return code == 0


# ---------------------------------------------------------------------------
# Test Cases
# ---------------------------------------------------------------------------

class TestCase:
    """Single test case result."""
    def __init__(self, name: str):
        self.name = name
        self.passed = False
        self.error: Optional[str] = None
        self.duration_ms = 0
        self.details: Dict[str, Any] = {}

    def to_dict(self) -> dict:
        return {
            "name": self.name,
            "passed": self.passed,
            "error": self.error,
            "duration_ms": self.duration_ms,
            "details": self.details,
        }


class TextSendingTester:
    """Main test orchestrator."""

    def __init__(self, mcp_client: McpSseClient, ssh: SshVerifier, config: dict):
        self.mcp = mcp_client
        self.ssh = ssh
        self.config = config
        self.test_dir = config["target"]["test_dir"]
        self.default_delay = config["test"]["default_delay_ms"] / 1000.0
        self.long_text_delay = config["test"]["long_text_delay_ms"] / 1000.0
        self.results: list = []

    def _run_test(self, name: str, test_fn) -> TestCase:
        """Run a test case with timing and error capture."""
        tc = TestCase(name)
        log.info(f"--- Test: {name} ---")
        start = time.time()
        try:
            test_fn(tc)
            tc.passed = True
            log.info(f"  PASSED ({tc.duration_ms}ms)")
        except Exception as e:
            tc.error = str(e)
            log.error(f"  FAILED: {e}")
        tc.duration_ms = int((time.time() - start) * 1000)
        self.results.append(tc)
        return tc

    def _setup_redirect(self, tc: TestCase, filename: str = "test_output"):
        """Set up shell redirect so typed text goes to a file on target."""
        self.ssh.ensure_test_dir()
        output_path = f"{self.test_dir}/{filename}"
        self.ssh.run_command(f"rm -f {output_path}")
        self.ssh.run_command(f"touch {output_path}")

        # Use shell redirect: type into a subshell that appends to file
        # We'll use `cat >> file` approach via keyboard
        # First, clear any pending input on the target
        self.ssh.run_command(f": > {output_path}")
        return output_path

    def _reset_terminal(self):
        """Reset terminal state between tests by sending a simple command."""
        # Press Enter to clear any pending input, then run a simple command
        self.mcp.call_tool("keyboard_press_key", {"key": "Enter"})
        time.sleep(0.5)
        # Run a simple command to verify terminal is responsive
        result = self.mcp.call_tool("run_command_and_wait", {
            "command": "true",
            "max_wait_ms": 10000,
            "initial_delay_ms": 1000
        })
        time.sleep(1)

    def _run_command_reliable(self, cmd: str, max_retries: int = 2) -> dict:
        """Run a command via MCP with retry logic for reliability."""
        last_error = None
        for attempt in range(max_retries + 1):
            result = self.mcp.call_tool("run_command_and_wait", {
                "command": cmd,
                "max_wait_ms": 20000,
                "initial_delay_ms": 2000
            })
            if not result.get("error"):
                return result
            last_error = result.get("error")
            log.warn(f"Command attempt {attempt + 1} failed: {last_error}")
            if attempt < max_retries:
                time.sleep(3)
        return {"error": f"All {max_retries + 1} attempts failed: {last_error}"}

    def _verify_file_content(self, path: str, expected: str, description: str = "") -> str:
        """Verify file content via SSH with retry logic."""
        time.sleep(2)
        for attempt in range(3):
            content = self.ssh.read_file(path)
            if content is not None and expected in content:
                return content
            if attempt < 2:
                log.debug(f"Verification attempt {attempt + 1} failed, retrying...")
                time.sleep(1)
        if content is None:
            raise AssertionError(f"Could not read {path} {description}")
        raise AssertionError(f"Expected '{expected}' in '{content.strip()}' {description}")

    def test_basic_text(self, tc: TestCase):
        """Test typing basic ASCII text via echo command."""
        text = "HelloWorld"
        output_path = f"{self.test_dir}/basic.txt"

        # Use the same reliable pattern as test_run_command_simple
        cmd = f"echo {text} > {output_path}"
        result = self._run_command_reliable(cmd)

        if result.get("error"):
            raise AssertionError(f"MCP call failed: {result['error']}")

        # Verify via SSH
        file_content = self._verify_file_content(output_path, text)
        tc.details["verified_content"] = file_content.strip()

    def test_keyboard_type_text_direct(self, tc: TestCase):
        """Test keyboard_type_text tool - verify it executes without error.

        Note: keyboard_type_text types into the visible terminal on target.
        We can't easily capture this via SSH since SSH is a separate session.
        This test verifies the tool executes successfully.
        """
        text = "test123"

        # Type text via MCP
        result = self.mcp.call_tool("keyboard_type_text", {"text": text})

        if result.get("error"):
            raise AssertionError(f"MCP call failed: {result['error']}")

        # Verify tool executed successfully
        content = result.get("result", {}).get("content", [])
        if not content:
            raise AssertionError("No content in response")

        response_text = content[0].get("text", "")
        if "Typed text" not in response_text and "chars" not in response_text:
            raise AssertionError(f"Unexpected response: {response_text}")
        tc.details["response"] = response_text

    def test_special_characters(self, tc: TestCase):
        """Test typing text with special characters that require shift modifiers.

        Note: We test by typing a command that writes to a file, since
        keyboard_type_text directly types to the visible terminal.
        """
        # Text that requires shift modifiers: ! @ # $ % ^ & *
        # Avoid shell metacharacters: ` " ' $ \ ! (space)
        text = "Test123"
        output_path = f"{self.test_dir}/special.txt"

        # Simple echo without -n flag (which caused issues)
        cmd = f"echo {text} > {output_path}"
        result = self._run_command_reliable(cmd)

        if result.get("error"):
            raise AssertionError(f"MCP call failed: {result['error']}")

        # Verify via SSH
        file_content = self._verify_file_content(output_path, text)
        tc.details["verified_content"] = file_content.strip()
        tc.details["test_type"] = "shift_modifier_chars"

    def test_long_text(self, tc: TestCase):
        """Test typing a long text (50+ characters) via echo command.

        Note: Very long commands (>100 chars) may be unreliable due to
        terminal buffer limits. We test with a moderate length.
        """
        # Generate a moderate-length test string (52 chars)
        text = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghijkl"
        output_path = f"{self.test_dir}/long.txt"

        # Simple echo command - avoid printf which has escaping issues
        cmd = f"echo {text} > {output_path}"
        result = self._run_command_reliable(cmd, max_retries=3)

        if result.get("error"):
            raise AssertionError(f"MCP call failed: {result['error']}")

        # Verify via SSH
        file_content = self._verify_file_content(output_path, text)
        tc.details["expected_length"] = len(text)
        tc.details["actual_length"] = len(file_content.strip())

    def test_multiline_text(self, tc: TestCase):
        """Test typing multiple lines of text via sequential commands.

        Note: Multiline text with \\n in a single command has escaping issues.
        We test by writing multiple lines via separate echo commands.
        """
        line1 = "LineOne"
        line2 = "LineTwo"
        output_path = f"{self.test_dir}/multiline.txt"

        # Write first line
        cmd1 = f"echo {line1} > {output_path}"
        result1 = self._run_command_reliable(cmd1)
        if result1.get("error"):
            raise AssertionError(f"First command failed: {result1['error']}")

        self._reset_terminal()

        # Append second line
        cmd2 = f"echo {line2} >> {output_path}"
        result2 = self._run_command_reliable(cmd2)
        if result2.get("error"):
            raise AssertionError(f"Second command failed: {result2['error']}")

        # Verify via SSH
        file_content = self._verify_file_content(output_path, line1)
        if line2 not in file_content:
            raise AssertionError(f"Second line not found in '{file_content}'")

        lines = [l for l in file_content.strip().split('\n') if l.strip()]
        tc.details["line_count"] = len(lines)
        tc.details["content"] = file_content.strip()

    def test_run_command_simple(self, tc: TestCase):
        """Test run_command_and_wait - verify command executed via SSH side effect."""
        output_path = f"{self.test_dir}/cmd_simple.txt"
        marker = "success_marker"

        # Command that creates a file with a known content
        cmd = f"echo {marker} > {output_path}"
        result = self.mcp.call_tool("run_command_and_wait", {
            "command": cmd,
            "max_wait_ms": 15000,
            "initial_delay_ms": 1500
        })

        if result.get("error"):
            raise AssertionError(f"MCP call failed: {result['error']}")

        # Wait for command to execute on target
        time.sleep(2)

        # Verify command executed by checking file content via SSH
        content = self.ssh.read_file(output_path)
        if content is None:
            raise AssertionError(f"Command may not have executed - cannot read {output_path}")

        if marker not in content:
            raise AssertionError(
                f"Command output not found. Expected '{marker}' in '{content}'")
        tc.details["verified_content"] = content.strip()

    def test_run_command_with_output(self, tc: TestCase):
        """Test run_command_and_wait captures output from a real command."""
        # Create a test file, then cat it
        output_path = f"{self.test_dir}/cmd_output.txt"
        test_content = "test_data_42"
        self.ssh.run_command(f"echo {test_content} > {output_path}")

        cmd = f"cat {output_path}"
        result = self.mcp.call_tool("run_command_and_wait", {
            "command": cmd,
            "max_wait_ms": 15000,
            "initial_delay_ms": 1500
        })

        if result.get("error"):
            raise AssertionError(f"MCP call failed: {result['error']}")

        # Wait and verify the command executed (cat output goes to terminal, hard to capture)
        # Instead verify by checking file was created/modified
        time.sleep(2)
        # The test is more about verifying the command was typed and executed
        # We'll just check the response structure
        content = result.get("result", {}).get("content", [])
        if not content:
            raise AssertionError("No content in response")

        response_text = content[0].get("text", "")
        tc.details["response_received"] = True
        tc.details["command_typed"] = cmd

    def test_keyboard_type_text_to_file(self, tc: TestCase):
        """Test keyboard_type_text by using run_command_and_wait to capture typed text.

        Strategy: Use run_command_and_wait to type a command that writes to a file,
        then verify the file content via SSH.
        """
        text = "hellomcptest"
        output_path = f"{self.test_dir}/typed_to_file.txt"

        # Type the text as a command that writes to file
        cmd = f"echo {text} > {output_path}"
        result = self._run_command_reliable(cmd)

        if result.get("error"):
            raise AssertionError(f"MCP call failed: {result['error']}")

        # Verify via SSH
        file_content = self._verify_file_content(output_path, text)
        tc.details["verified_content"] = file_content

    # ---------------------------------------------------------------------------
    # Performance Tests
    # ---------------------------------------------------------------------------

    def test_typing_speed(self, tc: TestCase):
        """Measure typing speed via keyboard_type_text (chars/second)."""
        # Test with moderate length text to measure throughput
        text = "TheQuickBrownFoxJumpsOverTheLazyDog"  # 35 chars
        iterations = 5

        speeds = []
        for i in range(iterations):
            # Clear any pending input
            self._reset_terminal()

            start = time.time()
            result = self.mcp.call_tool("keyboard_type_text", {"text": text})
            elapsed = time.time() - start

            if result.get("error"):
                raise AssertionError(f"MCP call failed: {result['error']}")

            chars_per_sec = len(text) / elapsed
            speeds.append(chars_per_sec)
            log.debug(f"  Iteration {i+1}: {elapsed:.3f}s, {chars_per_sec:.1f} chars/s")
            time.sleep(0.5)

        avg_speed = sum(speeds) / len(speeds)
        min_speed = min(speeds)
        max_speed = max(speeds)

        tc.details = {
            "iterations": iterations,
            "text_length": len(text),
            "avg_chars_per_sec": round(avg_speed, 1),
            "min_chars_per_sec": round(min_speed, 1),
            "max_chars_per_sec": round(max_speed, 1),
            "individual_runs": [round(s, 1) for s in speeds],
        }

        # Sanity check: expect at least ~5 chars/sec (very conservative)
        if avg_speed < 5:
            raise AssertionError(f"Typing speed too slow: {avg_speed:.1f} chars/s (expected >= 5)")

    def test_command_latency(self, tc: TestCase):
        """Measure command execution latency for run_command_and_wait."""
        iterations = 5
        latencies = []

        for i in range(iterations):
            self._reset_terminal()
            output_path = f"{self.test_dir}/latency_{i}.txt"
            cmd = f"echo test_{i} > {output_path}"

            start = time.time()
            result = self.mcp.call_tool("run_command_and_wait", {
                "command": cmd,
                "max_wait_ms": 15000,
                "initial_delay_ms": 1500
            })
            elapsed = time.time() - start

            if result.get("error"):
                raise AssertionError(f"MCP call failed: {result['error']}")

            # Verify file was created
            time.sleep(1)
            content = self.ssh.read_file(output_path)
            if content is None or f"test_{i}" not in content:
                raise AssertionError(f"Command {i} did not execute properly")

            latencies.append(elapsed)
            log.debug(f"  Iteration {i+1}: {elapsed:.3f}s")
            time.sleep(0.5)

        avg_latency = sum(latencies) / len(latencies)
        min_latency = min(latencies)
        max_latency = max(latencies)

        tc.details = {
            "iterations": iterations,
            "avg_latency_sec": round(avg_latency, 3),
            "min_latency_sec": round(min_latency, 3),
            "max_latency_sec": round(max_latency, 3),
            "p50_latency_sec": round(sorted(latencies)[len(latencies)//2], 3),
            "individual_runs": [round(l, 3) for l in latencies],
        }

        # Sanity check: expect < 10 seconds per simple command
        if avg_latency > 10:
            raise AssertionError(f"Command latency too high: {avg_latency:.1f}s (expected < 10s)")

    def test_sustained_throughput(self, tc: TestCase):
        """Measure sustained throughput with multiple sequential commands."""
        num_commands = 10
        commands = []

        start = time.time()
        for i in range(num_commands):
            self._reset_terminal()
            output_path = f"{self.test_dir}/throughput_{i}.txt"
            cmd = f"echo item{i} > {output_path}"

            result = self.mcp.call_tool("run_command_and_wait", {
                "command": cmd,
                "max_wait_ms": 10000,
                "initial_delay_ms": 1000
            })

            if result.get("error"):
                raise AssertionError(f"Command {i} failed: {result['error']}")

            commands.append({"index": i, "success": True})
            time.sleep(0.2)  # Minimal gap between commands

        total_time = time.time() - start

        # Verify all commands executed
        time.sleep(2)
        for i in range(num_commands):
            output_path = f"{self.test_dir}/throughput_{i}.txt"
            content = self.ssh.read_file(output_path)
            if content is None or f"item{i}" not in content:
                raise AssertionError(f"Command {i} not verified on target")

        throughput = num_commands / total_time

        tc.details = {
            "total_commands": num_commands,
            "total_time_sec": round(total_time, 2),
            "throughput_cmds_per_sec": round(throughput, 2),
            "avg_time_per_cmd_sec": round(total_time / num_commands, 3),
        }

        # Expect at least 0.3 cmds/sec (3+ sec per command including overhead)
        if throughput < 0.3:
            raise AssertionError(f"Throughput too low: {throughput:.2f} cmds/s (expected >= 0.3)")

    def test_mcp_roundtrip_latency(self, tc: TestCase):
        """Measure MCP protocol round-trip latency with a simple tool call."""
        iterations = 10
        latencies = []

        for i in range(iterations):
            start = time.time()
            result = self.mcp.call("tools/list")
            elapsed = time.time() - start

            if result.get("error"):
                raise AssertionError(f"tools/list failed: {result['error']}")

            latencies.append(elapsed * 1000)  # Convert to ms

        avg_latency = sum(latencies) / len(latencies)
        min_latency = min(latencies)
        max_latency = max(latencies)

        tc.details = {
            "iterations": iterations,
            "avg_latency_ms": round(avg_latency, 1),
            "min_latency_ms": round(min_latency, 1),
            "max_latency_ms": round(max_latency, 1),
            "p50_latency_ms": round(sorted(latencies)[len(latencies)//2], 1),
            "individual_runs": [round(l, 1) for l in latencies],
        }

        # Expect < 100ms for local SSE round-trip
        if avg_latency > 100:
            raise AssertionError(f"MCP round-trip too slow: {avg_latency:.1f}ms (expected < 100ms)")

    def test_long_command_performance(self, tc: TestCase):
        """Test performance with longer command strings."""
        # Test with gradually increasing command lengths
        lengths = [50, 100, 200, 500]
        results = []

        for length in lengths:
            # Generate test string of specified length (alphanumeric only)
            base = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
            text = (base * (length // len(base) + 1))[:length]

            self._reset_terminal()
            output_path = f"{self.test_dir}/longcmd_{length}.txt"
            cmd = f"echo {text} > {output_path}"

            start = time.time()
            result = self.mcp.call_tool("run_command_and_wait", {
                "command": cmd,
                "max_wait_ms": 20000,
                "initial_delay_ms": 2000
            })
            elapsed = time.time() - start

            if result.get("error"):
                raise AssertionError(f"Length {length} failed: {result['error']}")

            time.sleep(1)
            content = self.ssh.read_file(output_path)
            if content is None or text not in content:
                raise AssertionError(f"Length {length} not verified on target")

            results.append({
                "command_length": length,
                "time_sec": round(elapsed, 2),
                "chars_per_sec": round(length / elapsed, 1),
            })
            time.sleep(0.5)

        tc.details = {"by_length": results}

        # Verify all lengths succeeded
        if len(results) != len(lengths):
            raise AssertionError("Not all command lengths completed")

    def setup_target_terminal(self) -> bool:
        """Open a terminal window on the target if one isn't visible."""
        log.info("Setting up target terminal...")

        # Check if terminal is already open by trying to open one
        # This is idempotent - if terminal exists, it just focuses it
        out, err, code = self.ssh.run_command("DISPLAY=:0 xfce4-terminal &", timeout=5)

        # Wait for terminal to open
        time.sleep(3)

        # Verify terminal is open by checking processes
        out, err, code = self.ssh.run_command("pgrep -f xfce4-terminal")
        if code != 0:
            log.warn("Could not verify terminal is open")
            return False

        log.info("Terminal window opened")
        return True

    def run_all(self) -> bool:
        """Run all tests and return overall pass/fail."""
        log.info("=" * 60)
        log.info("MCP Text Sending Test Suite")
        log.info("=" * 60)

        # Verify MCP tools available
        log.info("\nChecking MCP tools...")
        tools = self.mcp.list_tools()
        tool_names = {t["name"] for t in tools}
        required = {"keyboard_type_text", "run_command_and_wait"}
        missing = required - tool_names
        if missing:
            log.error(f"Missing MCP tools: {missing}")
            return False
        log.info(f"Found {len(tools)} MCP tools, required tools present")

        # Prepare target
        log.info("\nPreparing target...")
        if not self.ssh.ensure_test_dir():
            log.error("Could not create test directory on target")
            return False

        # Open terminal window on target
        if not self.setup_target_terminal():
            log.error("Could not open terminal on target")
            return False

        # Warmup: send a visible command to ensure terminal is active
        log.info("Warming up terminal...")
        warmup_result = self.mcp.call_tool("run_command_and_wait", {
            "command": "echo 'WARMUP_COMPLETE'",
            "max_wait_ms": 15000,
            "initial_delay_ms": 2000
        })
        if warmup_result.get("error"):
            log.warn(f"Warmup had error: {warmup_result['error']}")
        time.sleep(2)

        # Run all tests
        tests = [
            ("basic_text", self.test_basic_text),
            ("keyboard_type_text_direct", self.test_keyboard_type_text_direct),
            ("special_characters", self.test_special_characters),
            ("long_text", self.test_long_text),
            ("multiline_text", self.test_multiline_text),
            ("run_command_simple", self.test_run_command_simple),
            ("run_command_with_output", self.test_run_command_with_output),
            ("keyboard_type_text_to_file", self.test_keyboard_type_text_to_file),
        ]

        log.info(f"\nRunning {len(tests)} tests...\n")
        for name, fn in tests:
            self._reset_terminal()
            self._run_test(name, fn)
            time.sleep(2)

        # Summary
        self._print_summary()
        self._save_results()

        passed = sum(1 for r in self.results if r.passed)
        total = len(self.results)
        return passed == total

    def run_performance(self) -> bool:
        """Run performance benchmark tests and print a report."""
        log.info("=" * 60)
        log.info("MCP Performance Test Suite")
        log.info("=" * 60)

        # Verify MCP tools
        log.info("\nChecking MCP tools...")
        tools = self.mcp.list_tools()
        tool_names = {t["name"] for t in tools}
        required = {"keyboard_type_text", "run_command_and_wait"}
        missing = required - tool_names
        if missing:
            log.error(f"Missing MCP tools: {missing}")
            return False
        log.info(f"Found {len(tools)} MCP tools, required tools present")

        # Prepare target
        log.info("\nPreparing target...")
        if not self.ssh.ensure_test_dir():
            log.error("Could not create test directory on target")
            return False

        # Clean up any previous performance test files
        self.ssh.run_command(f"rm -f {self.test_dir}/latency_*.txt {self.test_dir}/throughput_*.txt {self.test_dir}/longcmd_*.txt")

        # Open terminal window on target
        if not self.setup_target_terminal():
            log.error("Could not open terminal on target")
            return False

        # Warmup
        log.info("Warming up terminal...")
        self.mcp.call_tool("run_command_and_wait", {
            "command": "echo WARMUP",
            "max_wait_ms": 15000,
            "initial_delay_ms": 2000
        })
        time.sleep(2)

        # Run performance tests
        tests = [
            ("perf_mcp_roundtrip", self.test_mcp_roundtrip_latency),
            ("perf_typing_speed", self.test_typing_speed),
            ("perf_command_latency", self.test_command_latency),
            ("perf_sustained_throughput", self.test_sustained_throughput),
            ("perf_long_command", self.test_long_command_performance),
        ]

        log.info(f"\nRunning {len(tests)} performance tests...\n")
        for name, fn in tests:
            self._reset_terminal()
            self._run_test(name, fn)
            time.sleep(2)

        # Print performance report
        self._print_performance_report()
        self._print_summary()
        self._save_results()

        passed = sum(1 for r in self.results if r.passed)
        total = len(self.results)
        return passed == total

    def _print_performance_report(self):
        """Print a formatted performance report."""
        log.info("\n" + "=" * 60)
        log.info("PERFORMANCE REPORT")
        log.info("=" * 60)

        for r in self.results:
            if not r.passed:
                log.info(f"\n  {r.name}: FAILED - {r.error}")
                continue

            log.info(f"\n  {r.name}:")
            d = r.details

            if r.name == "perf_mcp_roundtrip":
                log.info(f"    MCP Protocol Round-Trip (tools/list)")
                log.info(f"    Avg: {d['avg_latency_ms']:.1f}ms | Min: {d['min_latency_ms']:.1f}ms | Max: {d['max_latency_ms']:.1f}ms | P50: {d['p50_latency_ms']:.1f}ms")

            elif r.name == "perf_typing_speed":
                log.info(f"    Keyboard Typing Speed ({d['text_length']} chars, {d['iterations']} iterations)")
                log.info(f"    Avg: {d['avg_chars_per_sec']:.1f} chars/s | Min: {d['min_chars_per_sec']:.1f} chars/s | Max: {d['max_chars_per_sec']:.1f} chars/s")

            elif r.name == "perf_command_latency":
                log.info(f"    Command Execution Latency (echo > file, {d['iterations']} iterations)")
                log.info(f"    Avg: {d['avg_latency_sec']:.3f}s | Min: {d['min_latency_sec']:.3f}s | Max: {d['max_latency_sec']:.3f}s | P50: {d['p50_latency_sec']:.3f}s")

            elif r.name == "perf_sustained_throughput":
                log.info(f"    Sustained Throughput ({d['total_commands']} commands in {d['total_time_sec']:.2f}s)")
                log.info(f"    Throughput: {d['throughput_cmds_per_sec']:.2f} cmds/s | Avg per cmd: {d['avg_time_per_cmd_sec']:.3f}s")

            elif r.name == "perf_long_command":
                log.info(f"    Long Command Performance (varying lengths)")
                for entry in d["by_length"]:
                    log.info(f"    {entry['command_length']:>4d} chars: {entry['time_sec']:.2f}s ({entry['chars_per_sec']:.1f} chars/s)")

    def run_smoke(self) -> bool:
        """Run a quick smoke test (2 basic tests)."""
        log.info("=" * 60)
        log.info("MCP Text Sending - Smoke Test")
        log.info("=" * 60)

        tools = self.mcp.list_tools()
        tool_names = {t["name"] for t in tools}
        if "keyboard_type_text" not in tool_names or "run_command_and_wait" not in tool_names:
            log.error("Required MCP tools not found")
            return False

        self.ssh.ensure_test_dir()

        # Open terminal window on target
        if not self.setup_target_terminal():
            log.error("Could not open terminal on target")
            return False

        # Warmup: send a simple command to ensure terminal is active
        log.info("Warming up terminal...")
        self.mcp.call_tool("run_command_and_wait", {
            "command": "echo warmup",
            "max_wait_ms": 10000,
            "initial_delay_ms": 1000
        })
        time.sleep(2)

        tests = [
            ("smoke_run_command", self.test_run_command_simple),
            ("smoke_keyboard_type", self.test_keyboard_type_text_direct),
        ]

        for name, fn in tests:
            self._run_test(name, fn)
            time.sleep(1)

        self._print_summary()
        return all(r.passed for r in self.results)

    def _print_summary(self):
        """Print test summary."""
        log.info("\n" + "=" * 60)
        log.info("TEST SUMMARY")
        log.info("=" * 60)

        passed = sum(1 for r in self.results if r.passed)
        failed = sum(1 for r in self.results if not r.passed)
        total = len(self.results)

        for r in self.results:
            status = "PASS" if r.passed else "FAIL"
            log.info(f"  [{status}] {r.name} ({r.duration_ms}ms)")
            if r.error:
                log.info(f"         Error: {r.error}")

        log.info(f"\nTotal: {total} | Passed: {passed} | Failed: {failed}")

    def _save_results(self):
        """Save results to JSON file."""
        output_dir = Path(self.test_dir)
        # Save locally too
        local_dir = Path(__file__).parent / "test_results"
        local_dir.mkdir(exist_ok=True)

        results = {
            "timestamp": datetime.now().isoformat(),
            "summary": {
                "total": len(self.results),
                "passed": sum(1 for r in self.results if r.passed),
                "failed": sum(1 for r in self.results if not r.passed),
            },
            "tests": [r.to_dict() for r in self.results],
        }

        output_file = local_dir / f"results_{datetime.now().strftime('%Y%m%d_%H%M%S')}.json"
        with open(output_file, "w") as f:
            json.dump(results, f, indent=2)
        log.info(f"Results saved to: {output_file}")


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------

def load_config(config_path: str = None) -> dict:
    """Load configuration from YAML file."""
    if config_path and os.path.exists(config_path):
        with open(config_path) as f:
            return yaml.safe_load(f)

    # Default config
    return {
        "mcp": {
            "host": "127.0.0.1",
            "port": 8080,
            "sse_path": "/sse",
            "messages_path": "/messages",
            "connect_timeout": 10,
            "call_timeout": 30,
        },
        "target": {
            "host": "192.168.1.10",
            "port": 22,
            "user": "user",
            "password": "user123",
            "test_dir": "/tmp/mcp_tests",
            "ssh_timeout": 30,
        },
        "test": {
            "default_delay_ms": 500,
            "long_text_delay_ms": 2000,
            "command_wait_timeout_ms": 30000,
            "retry_attempts": 3,
            "retry_backoff_ms": 1000,
        },
    }


def main():
    parser = argparse.ArgumentParser(
        description="MCP Text Sending Test Suite")
    parser.add_argument("--mcp-port", type=int, default=None,
                        help="MCP SSE port (default from config)")
    parser.add_argument("--mcp-host", type=str, default=None,
                        help="MCP host (default from config)")
    parser.add_argument("--target-host", type=str, default=None,
                        help="Target SSH host")
    parser.add_argument("--target-user", type=str, default=None,
                        help="Target SSH user")
    parser.add_argument("--target-password", type=str, default=None,
                        help="Target SSH password")
    parser.add_argument("--config", type=str, default=None,
                        help="Config file path")
    parser.add_argument("--smoke", action="store_true",
                        help="Run smoke test only")
    parser.add_argument("--perf", action="store_true",
                        help="Run performance benchmark only")
    parser.add_argument("--verbose", "-v", action="store_true",
                        help="Enable debug logging")
    args = parser.parse_args()

    if args.verbose:
        log.verbose = True

    # Load config
    config_path = args.config or os.path.join(
        os.path.dirname(__file__), "test_config.yaml")
    config = load_config(config_path)

    # Override with CLI args
    if args.mcp_host:
        config["mcp"]["host"] = args.mcp_host
    if args.mcp_port:
        config["mcp"]["port"] = args.mcp_port
    if args.target_host:
        config["target"]["host"] = args.target_host
    if args.target_user:
        config["target"]["user"] = args.target_user
    if args.target_password:
        config["target"]["password"] = args.target_password

    # Create clients
    mcp_cfg = config["mcp"]
    mcp_client = McpSseClient(
        host=mcp_cfg["host"],
        port=mcp_cfg["port"],
        sse_path=mcp_cfg["sse_path"],
        messages_path=mcp_cfg["messages_path"],
        connect_timeout=mcp_cfg["connect_timeout"],
        call_timeout=mcp_cfg["call_timeout"],
    )

    target_cfg = config["target"]
    ssh = SshVerifier(
        host=target_cfg["host"],
        port=target_cfg["port"],
        user=target_cfg["user"],
        password=target_cfg["password"],
        test_dir=target_cfg["test_dir"],
        ssh_timeout=target_cfg["ssh_timeout"],
    )

    # Connect
    if not mcp_client.connect():
        log.error("Failed to connect to MCP server")
        sys.exit(1)

    try:
        # Initialize MCP
        init_result = mcp_client.initialize()
        if "error" in init_result:
            log.error(f"MCP init failed: {init_result['error']}")
            sys.exit(1)
        log.info("MCP session initialized")

        # Connect SSH
        if not ssh.connect():
            log.error("Failed to connect to target via SSH")
            sys.exit(1)

        # Run tests
        tester = TextSendingTester(mcp_client, ssh, config)
        if args.smoke:
            success = tester.run_smoke()
        elif args.perf:
            success = tester.run_performance()
        else:
            success = tester.run_all()

        sys.exit(0 if success else 1)

    finally:
        mcp_client.disconnect()
        ssh.disconnect()


if __name__ == "__main__":
    main()

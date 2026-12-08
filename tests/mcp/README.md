# MCP Text Sending Test Suite

End-to-end integration tests for MCP text sending (`keyboard_type_text`, `run_command_and_wait`) against a target machine. Verifies that text typed via MCP HID keyboard emulation arrives correctly on the target, using SSH for independent verification.

---

## Table of Contents

1. [Overview](#overview)
2. [Prerequisites](#prerequisites)
3. [Quick Start](#quick-start)
4. [Test Cases](#test-cases)
5. [Configuration](#configuration)
6. [Architecture](#architecture)
7. [Running Tests](#running-tests)
8. [CI/CD Integration](#cicd-integration)
9. [Troubleshooting](#troubleshooting)
10. [Adding New Tests](#adding-new-tests)

---

## Overview

This test suite validates the full text sending pipeline:

```
Test Suite → MCP SSE → Openterface QT → HID Keyboard → Target Terminal
                                                          ↓
Test Suite ← SSH ←────────────────────────────────── Target Filesystem
```

Each test:
1. Sends text or commands to the target via MCP
2. Independently verifies the result via SSH
3. Records pass/fail with timing and details

### What's Tested

| Tool | What It Does | How It's Verified |
|------|-------------|-------------------|
| `keyboard_type_text` | Types text character-by-character via HID | MCP response validation |
| `run_command_and_wait` | Types a command + Enter, waits for idle | SSH file content check |

### What's NOT Tested Here

- Unit tests for `McpToolHandler` — see `tests/mcp/test_mcp_tool_handler.cpp`
- Protocol/SSE transport tests — see `tests/mcp/test_mcp_sse_transport.cpp`
- Layout switching tests — see `test_mcp_keyboard_layouts.py`

---

## Prerequisites

### On the Host (where MCP server runs)

- **Python 3.8+** with packages:
  ```bash
  pip install requests paramiko pyyaml
  ```
- **curl** (for SSE stream)
- **MCP server running** on `127.0.0.1:8080` (SSE transport)

### On the Target Machine

- **SSH server** running and accessible
- **Terminal window open** (xfce4-terminal, gnome-terminal, etc.)
- **User account** with write access to test directory
- **Display** connected (KVM must see the screen for `run_command_and_wait`)

### Network

- Host must reach target via SSH (port 22)
- MCP server must be reachable on configured port

---

## Quick Start

```bash
# 1. Ensure MCP server is running
./openterfaceQT --mcp-sse-port 8080

# 2. Ensure terminal is open on target
ssh user@192.168.1.10 "DISPLAY=:0 xfce4-terminal &"

# 3. Run smoke test (2 tests, ~1 minute)
cd tests/mcp
python3 test_mcp_text_sending.py --smoke --verbose

# 4. Run full test suite (8 tests, ~8 minutes)
python3 test_mcp_text_sending.py --verbose
```

---

## Test Cases

### Smoke Test (`--smoke`)

Quick validation that the pipeline works:

| Test | Tool | Verification |
|------|------|-------------|
| `smoke_run_command` | `run_command_and_wait` | SSH checks file created by `echo marker > file` |
| `smoke_keyboard_type` | `keyboard_type_text` | MCP response contains "Typed text" |

### Full Suite

| # | Test | Tool | What It Validates | Verification |
|---|------|------|-------------------|-------------|
| 1 | `basic_text` | `run_command_and_wait` | Basic ASCII text (`echo HelloWorld > file`) | SSH file content |
| 2 | `keyboard_type_text_direct` | `keyboard_type_text` | Tool executes without error | MCP response |
| 3 | `special_characters` | `run_command_and_wait` | Text with uppercase/numbers | SSH file content |
| 4 | `long_text` | `run_command_and_wait` | 52-character string | SSH file content |
| 5 | `multiline_text` | `run_command_and_wait` | Multiple lines via sequential commands | SSH file content |
| 6 | `run_command_simple` | `run_command_and_wait` | Simple command execution | SSH file content |
| 7 | `run_command_with_output` | `run_command_and_wait` | Command with output capture | MCP response |
| 8 | `keyboard_type_text_to_file` | `run_command_and_wait` | Text typed to file | SSH file content |

### Performance Tests (`--perf`)

Benchmarks measuring latency, throughput, and typing speed:

| # | Test | What It Measures | Threshold |
|---|------|-----------------|-----------|
| 1 | `perf_mcp_roundtrip` | MCP protocol round-trip latency (`tools/list`) | Avg < 100ms |
| 2 | `perf_typing_speed` | `keyboard_type_text` throughput (chars/sec) | Avg >= 5 chars/s |
| 3 | `perf_command_latency` | `run_command_and_wait` execution time (echo > file) | Avg < 10s |
| 4 | `perf_sustained_throughput` | Sequential command throughput (10 commands) | >= 0.3 cmds/s |
| 5 | `perf_long_command` | Performance with increasing command lengths (50–500 chars) | All lengths succeed |

Each performance test runs multiple iterations and reports avg/min/max/P50 statistics. Results are printed in a formatted performance report and saved to JSON.

### Test Execution Flow

```
1. Connect to MCP SSE → get sessionId
2. Initialize MCP session
3. Connect to target via SSH
4. Create test directory on target
5. Open terminal window on target (DISPLAY=:0 xfce4-terminal)
6. Warmup: send "echo WARMUP_COMPLETE" to activate terminal
7. For each test:
   a. Reset terminal (press Enter, run "true")
   b. Execute MCP tool call
   c. Retry up to 3 times on failure
   d. Verify result via SSH (with 3 retries)
   e. Record pass/fail with timing
8. Print summary and save JSON report
```

---

## Configuration

### Config File: `test_config.yaml`

```yaml
mcp:
  host: "127.0.0.1"
  port: 8080
  sse_path: "/sse"
  messages_path: "/messages"
  connect_timeout: 10
  call_timeout: 60          # 60s for run_command_and_wait

target:
  host: "192.168.1.10"
  port: 22
  user: "user"
  password: "user123"
  test_dir: "/tmp/mcp_tests"
  ssh_timeout: 30

test:
  default_delay_ms: 500
  long_text_delay_ms: 2000
  command_wait_timeout_ms: 30000
  retry_attempts: 3
  retry_backoff_ms: 1000
```

### CLI Overrides

```bash
python3 test_mcp_text_sending.py \
  --mcp-host 10.0.0.1 \
  --mcp-port 9090 \
  --target-host 192.168.1.20 \
  --target-user admin \
  --target-password secret \
  --config /path/to/custom_config.yaml
```

---

## Architecture

### Components

```
┌─────────────────────────────────────────────────────────────┐
│                    test_mcp_text_sending.py                  │
│                                                             │
│  ┌─────────────────┐   ┌──────────────┐   ┌─────────────┐ │
│  │  McpSseClient   │   │ SshVerifier  │   │  Tester     │ │
│  │                 │   │              │   │             │ │
│  │ • connect()     │   │ • connect()  │   │ • run_all() │ │
│  │ • call_tool()   │   │ • run_cmd()  │   │ • _run_test │ │
│  │ • list_tools()  │   │ • read_file()│   │ • retry     │ │
│  │ • disconnect()  │   │ • write_file │   │ • verify    │ │
│  └───────┬─────────┘   └──────┬───────┘   └──────┬──────┘ │
│          │                    │                    │        │
│          └────────────────────┼────────────────────┘        │
│                               │                              │
│  ┌────────────────────────────▼──────────────────────────┐  │
│  │  TestCase (result container)                           │  │
│  │  { name, passed, error, duration_ms, details }         │  │
│  └────────────────────────────────────────────────────────┘  │
└─────────────────────────────────────────────────────────────┘
```

### Key Design Decisions

1. **SSH verification is independent** — Tests don't trust MCP responses alone; they verify via a separate SSH channel.

2. **Retry logic** — Both MCP calls and SSH verification retry up to 3 times with backoff, handling transient failures.

3. **Terminal reset between tests** — Each test presses Enter and runs `true` to ensure a clean prompt.

4. **No shell quoting complexity** — Tests use simple `echo text > file` patterns, avoiding complex shell escaping.

5. **Terminal auto-open** — `setup_target_terminal()` opens xfce4-terminal via SSH if no terminal is visible.

---

## Running Tests

### Standalone

```bash
# From project root
cd tests/mcp

# Smoke test (fast, 2 tests)
python3 test_mcp_text_sending.py --smoke

# Full suite (8 tests)
python3 test_mcp_text_sending.py

# Performance benchmark (5 tests)
python3 test_mcp_text_sending.py --perf

# Verbose output
python3 test_mcp_text_sending.py --verbose

# Custom config
python3 test_mcp_text_sending.py --config my_config.yaml
```

### Via CTest

```bash
# Build with tests
cd build
cmake -DBUILD_TESTING=ON ..
cmake --build .

# Run text sending tests
ctest -R McpTextSending --output-on-failure

# Run smoke test only
ctest -R McpTextSendingSmoke --output-on-failure

# Run performance benchmark
ctest -R McpTextSendingPerf --output-on-failure
```

### Via Wrapper Script

```bash
cd tests/mcp
./test_mcp_text_sending.sh --smoke --verbose
```

The wrapper script auto-installs Python dependencies if missing.

### Expected Output

```
[09:14:34.668] INFO  Connecting to MCP SSE at http://127.0.0.1:8080/sse...
[09:14:34.872] INFO  Session ID: 7145ef18-3065-47c5-a17b-a81cc9b9afe9
[09:14:35.076] INFO  MCP session initialized
[09:14:35.076] INFO  Connecting to SSH user@192.168.1.10:22...
[09:14:35.307] INFO  SSH connected
[09:14:35.307] INFO  ============================================================
[09:14:35.307] INFO  MCP Text Sending Test Suite
[09:14:35.307] INFO  ============================================================
[09:14:35.307] INFO  Checking MCP tools...
[09:14:35.547] INFO  Found 28 MCP tools, required tools present
[09:14:35.547] INFO  Preparing target...
[09:14:35.557] INFO  Setting up target terminal...
[09:14:38.708] INFO  Terminal window opened
[09:14:38.708] INFO  Warming up terminal...
[09:15:02.655] INFO  Running 8 tests...
[09:15:18.132] INFO  --- Test: basic_text ---
[09:15:52.433] INFO    PASSED (0ms)
...
[09:22:08.993] INFO  TEST SUMMARY
[09:22:08.993] INFO    [PASS] basic_text (34300ms)
[09:22:08.993] INFO    [PASS] keyboard_type_text_direct (1890ms)
...
[09:22:08.993] INFO  Total: 8 | Passed: 8 | Failed: 0
```

### Performance Test Output

When running `--perf`, a detailed performance report is printed:

```
============================================================
PERFORMANCE REPORT
============================================================

  perf_mcp_roundtrip:
    MCP Protocol Round-Trip (tools/list)
    Avg: 12.5ms | Min: 8.2ms | Max: 25.1ms | P50: 10.3ms

  perf_typing_speed:
    Keyboard Typing Speed (35 chars, 5 iterations)
    Avg: 18.3 chars/s | Min: 15.2 chars/s | Max: 22.1 chars/s

  perf_command_latency:
    Command Execution Latency (echo > file, 5 iterations)
    Avg: 3.421s | Min: 2.891s | Max: 4.102s | P50: 3.301s

  perf_sustained_throughput:
    Sustained Throughput (10 commands in 38.52s)
    Throughput: 0.26 cmds/s | Avg per cmd: 3.852s

  perf_long_command:
    Long Command Performance (varying lengths)
      50 chars: 3.12s (16.0 chars/s)
     100 chars: 3.45s (29.0 chars/s)
     200 chars: 4.01s (49.9 chars/s)
     500 chars: 5.23s (95.6 chars/s)
```

---

## Interpreting Results

### Test Summary Format

Each test run produces a summary with pass/fail status:

```
[09:22:08.993] INFO  TEST SUMMARY
[09:22:08.993] INFO    [PASS] basic_text (34300ms)
[09:22:08.993] INFO    [PASS] keyboard_type_text_direct (1890ms)
[09:22:08.993] INFO    [FAIL] special_characters (2100ms)
[09:22:08.993] INFO         Error: Expected 'Test123' in ''
[09:22:08.993] INFO  Total: 3 | Passed: 2 | Failed: 1
```

**Fields:**
- `[PASS]` / `[FAIL]` — Test outcome
- `(XXXXms)` — Total duration including setup, MCP call, and verification
- `Error:` — Reason for failure (if any)

### Performance Metrics

#### MCP Round-Trip Latency (`perf_mcp_roundtrip`)
Measures the time for a `tools/list` request to travel from the test client → SSE → MCP server → response.

| Metric | Meaning | Good Value |
|--------|---------|------------|
| **Avg** | Average round-trip time | < 50ms (local), < 200ms (remote) |
| **Min** | Fastest observed | Baseline network/hardware performance |
| **Max** | Slowest observed | Indicates jitter or resource contention |
| **P50** | Median (50th percentile) | More stable than average |

**Interpretation:**
- < 50ms: Excellent (local machine)
- 50-100ms: Good (local network)
- 100-500ms: Acceptable (may indicate resource contention)
- > 500ms: Poor (investigate MCP server load or network issues)

#### Typing Speed (`perf_typing_speed`)
Measures how fast `keyboard_type_text` sends characters via HID.

| Metric | Meaning | Good Value |
|--------|---------|------------|
| **Avg chars/s** | Average typing throughput | ≥ 10 chars/s |
| **Min chars/s** | Slowest iteration | Detects timing anomalies |
| **Max chars/s** | Fastest iteration | Upper bound of hardware capability |

**Interpretation:**
- The HID protocol sends one character at a time with USB serial overhead
- Typical range: 10-50 chars/s depending on USB bus speed and target system
- < 5 chars/s: Very slow (may indicate USB or serial issues)
- 5-15 chars/s: Normal for HID emulation
- > 20 chars/s: Fast (optimized HID stack)

#### Command Latency (`perf_command_latency`)
Measures how long `run_command_and_wait` takes to type a command, execute it, and detect completion via camera/screen analysis.

| Metric | Meaning | Good Value |
|--------|---------|------------|
| **Avg latency** | Average time per command | 2-5s |
| **P50 latency** | Median execution time | More reliable than average |
| **Min/Max** | Range of observed times | Wide range indicates variability |

**Interpretation:**
- The command includes: typing (HID) + execution (target) + OCR/cursor detection (MCP server)
- 1-3s: Fast (simple command, good camera/OCR)
- 3-8s: Normal (typical for `echo > file`)
- 8-15s: Slow (may indicate OCR struggling or command complexity)
- > 15s: Investigate screen detection or terminal responsiveness

#### Sustained Throughput (`perf_sustained_throughput`)
Measures how many commands can be executed per second in a sustained workload.

| Metric | Meaning | Good Value |
|--------|---------|------------|
| **Throughput (cmds/s)** | Commands executed per second | ≥ 0.2 cmds/s |
| **Avg time per cmd** | Average wall-clock time per command | 3-5s |
| **Total time** | Total duration for all commands | Depends on count |

**Interpretation:**
- This includes terminal reset between commands
- 0.1-0.2 cmds/s: Slow (5-10s per command)
- 0.2-0.3 cmds/s: Normal (3-5s per command)
- > 0.3 cmds/s: Fast (< 3s per command)

#### Long Command Performance (`perf_long_command`)
Tests how command length affects execution time.

| Metric | Meaning | Good Value |
|--------|---------|------------|
| **Time (sec)** | Execution time for that command length | Should scale linearly |
| **Chars/s** | Throughput at that length | Should remain relatively stable |

**Interpretation:**
- Time should increase roughly linearly with command length (more characters to type)
- Chars/s should remain relatively stable across lengths
- If longer commands show significantly lower chars/s, it may indicate:
  - Terminal buffer limits
  - OCR struggling with long lines
  - Memory or performance issues on target

### JSON Report Format

All test results are saved to `tests/mcp/test_results/results_YYYYMMDD_HHMMSS.json`:

```json
{
  "timestamp": "2026-01-15T09:22:08.993",
  "summary": {
    "total": 8,
    "passed": 7,
    "failed": 1
  },
  "tests": [
    {
      "name": "basic_text",
      "passed": true,
      "error": null,
      "duration_ms": 34300,
      "details": {
        "verified_content": "HelloWorld"
      }
    },
    {
      "name": "perf_typing_speed",
      "passed": true,
      "error": null,
      "duration_ms": 12450,
      "details": {
        "iterations": 5,
        "text_length": 35,
        "avg_chars_per_sec": 18.3,
        "min_chars_per_sec": 15.2,
        "max_chars_per_sec": 22.1,
        "individual_runs": [18.5, 19.1, 17.8, 20.2, 15.9]
      }
    }
  ]
}
```

**Fields per test:**
- `name` — Test identifier
- `passed` — Boolean pass/fail
- `error` — Error message (null if passed)
- `duration_ms` — Total test duration in milliseconds
- `details` — Test-specific data (varies by test type)

### Troubleshooting Failed Tests

| Symptom | Likely Cause | Solution |
|---------|-------------|----------|
| All tests fail | MCP server not running | Start `./openterfaceQT --mcp-sse-port 8080` |
| All tests fail | SSH connection refused | Check target credentials and firewall |
| `basic_text` fails | Terminal not focused on target | Run `ssh user@target "DISPLAY=:0 xfce4-terminal &"` |
| `perf_*` tests fail | Target system slow or overloaded | Check target CPU/memory usage |
| `perf_typing_speed` low | USB bus contention or serial issues | Check USB device, try different port |
| `perf_command_latency` high | OCR/cursor detection struggling | Improve lighting, ensure terminal is visible |
| `perf_long_command` fails at length > 200 | Terminal buffer limit | Reduce command length or use `run_command_and_wait` for long text |

---

## CI/CD Integration

### GitHub Actions Example

```yaml
name: MCP Text Sending Tests
on: [push, pull_request]

jobs:
  test:
    runs-on: ubuntu-latest
    steps:
      - uses: actions/checkout@v4

      - name: Install dependencies
        run: pip install requests paramiko pyyaml

      - name: Start MCP server
        run: |
          ./openterfaceQT --mcp-sse-port 8080 &
          sleep 5

      - name: Run smoke test
        run: |
          cd tests/mcp
          python3 test_mcp_text_sending.py --smoke --verbose
        env:
          TARGET_HOST: ${{ secrets.TARGET_HOST }}
          TARGET_USER: ${{ secrets.TARGET_USER }}
          TARGET_PASSWORD: ${{ secrets.TARGET_PASSWORD }}

      - name: Upload results
        if: always()
        uses: actions/upload-artifact@v4
        with:
          name: test-results
          path: tests/mcp/test_results/
```

### Jenkins Example

```groovy
pipeline {
    agent any
    stages {
        stage('Test') {
            steps {
                sh '''
                    cd tests/mcp
                    python3 test_mcp_text_sending.py --verbose
                '''
            }
            post {
                always {
                    archiveArtifacts artifacts: 'tests/mcp/test_results/*.json'
                }
            }
        }
    }
}
```

---

## Troubleshooting

### Common Issues

| Symptom | Cause | Fix |
|---------|-------|-----|
| "Failed to connect to MCP SSE" | Server not running | Start `./openterfaceQT --mcp-sse-port 8080` |
| "SSH connection failed" | Wrong credentials or firewall | Check `test_config.yaml` target section |
| "Could not open terminal on target" | No DISPLAY or wrong display | Set `DISPLAY=:0` or check X server |
| "Expected 'X' in ''" | Terminal not focused or command not executed | Ensure terminal is visible on KVM screen |
| "No response for tools/call" | Timeout too short | Increase `call_timeout` in config |
| Tests pass individually but fail in suite | Terminal state degrades | `_reset_terminal()` between tests |

### Debug Mode

```bash
python3 test_mcp_text_sending.py --verbose
```

Verbose mode shows:
- SSH commands being executed
- MCP request/response details
- Retry attempts
- Timing information

### Manual Verification

```bash
# Check if MCP server is running
curl -s http://127.0.0.1:8080/sse -m 3

# Check SSH connectivity
ssh user@192.168.1.10 "echo 'SSH OK'"

# Check if terminal is open on target
ssh user@192.168.1.10 "pgrep -f xfce4-terminal"

# Check test directory
ssh user@192.168.1.10 "ls -la /tmp/mcp_tests/"
```

---

## Adding New Tests

### Template

```python
def test_new_feature(self, tc: TestCase):
    """Describe what this test validates."""
    # Setup
    output_path = f"{self.test_dir}/new_test.txt"

    # Execute MCP tool
    cmd = f"echo test_content > {output_path}"
    result = self._run_command_reliable(cmd)

    if result.get("error"):
        raise AssertionError(f"MCP call failed: {result['error']}")

    # Verify via SSH
    file_content = self._verify_file_content(output_path, "test_content")
    tc.details["verified_content"] = file_content.strip()
```

### Steps

1. Add test method to `TextSendingTester` class
2. Add to `tests` list in `run_all()`
3. Run with `--verbose` to debug
4. Update this README's test table

### Guidelines

- Use `_run_command_reliable()` for MCP calls (has retry logic)
- Use `_verify_file_content()` for SSH verification (has retry logic)
- Use `_reset_terminal()` between tests if needed
- Keep test strings simple (avoid shell metacharacters)
- Always verify via SSH, not just MCP response

---

## File Structure

```
tests/mcp/
├── test_mcp_text_sending.py      # Main test suite (916 lines)
├── test_mcp_text_sending.sh      # Wrapper script
├── test_config.yaml              # Configuration
├── CMakeLists.txt                # CTest integration
├── test_results/                 # JSON reports (generated)
│   └── results_YYYYMMDD_HHMMSS.json
├── test_mcp_tool_handler.cpp     # Unit tests (C++)
├── test_mcp_sse_transport.cpp    # Transport tests (C++)
├── test_mcp_protocol.cpp         # Protocol tests (C++)
└── test_mcp_server.cpp           # Server tests (C++)
```

---

## Related Documentation

- [MCP Server Reference](../../docs/MCP_SERVER.md) — Full MCP server documentation
- [MCP Client Configuration](../../docs/mcp_client_configuration.md) — How to connect clients
- [Keyboard Layout Tests](../test_mcp_keyboard_layouts.py) — Layout switching tests
- [Unit Tests](test_mcp_tool_handler.cpp) — C++ unit tests for McpToolHandler

---

## License

Same as Openterface QT — GPL v3. See [LICENSE](../../LICENSE).

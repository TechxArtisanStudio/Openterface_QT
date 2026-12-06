#!/usr/bin/env bash
#
# MCP Text Sending Test Suite - Wrapper Script
#
# Usage:
#   ./test_mcp_text_sending.sh [--smoke] [--verbose]
#   ./test_mcp_text_sending.sh --mcp-port 8080 --target-host 192.168.1.10
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

# Check dependencies
for cmd in python3 curl; do
    if ! command -v "$cmd" &>/dev/null; then
        echo "ERROR: '$cmd' not found. Please install it."
        exit 1
    fi
done

# Check Python packages
python3 -c "import requests, paramiko, yaml" 2>/dev/null || {
    echo "Installing required Python packages..."
    pip install --quiet requests paramiko pyyaml
}

echo "Running MCP Text Sending Test Suite..."
echo "Config: $SCRIPT_DIR/test_config.yaml"
echo ""

exec python3 "$SCRIPT_DIR/test_mcp_text_sending.py" "$@"

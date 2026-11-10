#!/bin/bash
root=$(cd "$(dirname "$0")/../.." && pwd)
python="$root/.venv/bin/python"
if [[ ! -x "$python" ]]; then
	python=python3
fi
exec "$python" "$(dirname "$0")/main.py" "$@"

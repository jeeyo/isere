"""Stands in for the `toml` package littlefs's scripts/test.py imports, where it isn't
installed (tools/raft.sh). Python's own tomllib reads littlefs's files from 3.15 on:
they have inline tables over several lines, which earlier versions reject."""
import tomllib


def load(f):
    text = f.read()
    return tomllib.loads(text if isinstance(text, str) else text.decode())

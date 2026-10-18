"""A connection to the engine's control port (127.0.0.1:47800) that has sent
the token the engine wrote to profiles/control.token at start, as the app
does. Pass profiles= when the engine runs with another --profiles dir."""
import json
import pathlib
import socket

ROOT = pathlib.Path(__file__).resolve().parents[1]


def connect(timeout=None, profiles=None):
    token = (pathlib.Path(profiles) if profiles else ROOT / "profiles") / "control.token"
    s = socket.create_connection(("127.0.0.1", 47800), timeout=timeout)
    s.sendall((json.dumps({"cmd": "auth", "token": token.read_text().strip() if token.exists() else ""}) + "\n").encode())
    return s

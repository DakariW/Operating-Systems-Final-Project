#!/bin/bash
cd "$(dirname "$0")"
openssl req -x509 -newkey rsa:2048 -nodes -days 365 -subj "/CN=chat-server" \
    -keyout server.key -out server.crt 2>/dev/null
chmod 600 server.key
echo "Made certs/server.crt and certs/server.key"

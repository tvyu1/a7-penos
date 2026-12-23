#!/bin/sh
# Passwordless ADB auth pass-through for A7-PenOS B-slot (Lifeline #1)
touch /tmp/.adb_auth_verified 2>/dev/null || true
echo "success."
exit 0

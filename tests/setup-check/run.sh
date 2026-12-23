#!/usr/bin/env bash
# Host test of the setup check's judgements and the provisioning profile reader. Mac only.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p build/setup-check-test
swiftc -swift-version 5 -o build/setup-check-test/test App/Models/SetupCheck.swift tests/setup-check/main.swift
build/setup-check-test/test

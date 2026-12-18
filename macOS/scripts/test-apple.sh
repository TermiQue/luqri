#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
xcrun swiftc -swift-version 6 Luqri/{AppleTranslation,TranslationModel,Suppliers,OnlineTranslators,UpdateChecker,Input,ScreenOCR,ImageTranslator,SerialWorkQueue,CloudServices,CloudUsage,CloudOCRImage,Aliyun,Volcengine,VolcengineOCR}.swift Tests/AppleServices.swift -o "$tmp/test"
"$tmp/test"

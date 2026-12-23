#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
test -n "$sdk"
bt="$sdk/build-tools/35.0.0"
jarfile="$sdk/platforms/android-35/android.jar"
test -x "$bt/aapt2" && test -f "$jarfile"
out="$PWD/out"
rm -rf "$out"
mkdir -p "$out/classes" "$out/dex" "$out/test"
javac -encoding UTF-8 -d "$out/test" VoiceCommands.java
java -cp "$out/test" vn.andy.smarthome.VoiceCommands
"$bt/aapt2" compile --dir res -o "$out/compiled.zip"
"$bt/aapt2" link -I "$jarfile" --manifest AndroidManifest.xml -o "$out/unsigned.apk" "$out/compiled.zip"
javac -encoding UTF-8 -source 8 -target 8 -bootclasspath "$jarfile" -d "$out/classes" MainActivity.java VoiceCommands.java
jar cf "$out/classes.jar" -C "$out/classes" .
"$bt/d8" --lib "$jarfile" --min-api 23 --output "$out/dex" "$out/classes.jar"
zip -j "$out/unsigned.apk" "$out/dex/classes.dex"
"$bt/zipalign" -f -p 4 "$out/unsigned.apk" "$out/aligned.apk"
key="$out/test-signing.jks"
trap 'rm -f "$key"' EXIT
keytool -genkeypair -keystore "$key" -storepass android -keypass android -alias andytest \
  -dname 'CN=Andy Smart Home Test Build' -keyalg RSA -keysize 2048 -validity 10000 -storetype JKS -noprompt
"$bt/apksigner" sign --ks "$key" --ks-key-alias andytest --ks-pass pass:android --key-pass pass:android \
  --out "$out/Andy_SmartHome_Voice.apk" "$out/aligned.apk"
"$bt/apksigner" verify --verbose "$out/Andy_SmartHome_Voice.apk"
"$bt/aapt" dump badging "$out/Andy_SmartHome_Voice.apk"

# iOS

The app file reader (IPA or extracted .app, Info.plist, frameworks, Mach-O platform and encryption checks) exists, and so does the image closure of an app over the Mac's shared cache, `/System/iOSSupport` and the app's embedded frameworks (`closure` example); `relift import` and `relift build` take a decrypted app and lift its closure through the macOS stage, tested with a synthetic app only; `relift run` refuses iOS apps.

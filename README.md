# WiniOS

CrossOver-style Windows app runner for iOS 27+ (Wine + x86→ARM64 translation), sideloaded with Sideloadly.

- Overview: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- Plan: [docs/ROADMAP.md](docs/ROADMAP.md)
- Install: [docs/SIDELOADING.md](docs/SIDELOADING.md)

```sh
brew install xcodegen
./scripts/package-ipa.sh      # → build/WiniOS.ipa
xcodegen generate && open WiniOS.xcodeproj   # to work in Xcode
```

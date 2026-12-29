# Icon

`VirtualSpeakers.icon` is the icon of the device in Audio MIDI Setup, and that of the
settings app: one real speaker, with virtual ones of glass behind it. The speaker has a V-shaped horn, for
"virtual", with the source of the sound at its bottom.

Keep the speaker unlike the `hifispeaker` symbols of SF Symbols: no upright box with two round drivers one above
the other. An earlier version was too close to them, and Apple's license forbids its symbols, and images
confusingly similar to them, in app icons.

- `VirtualSpeakers.icon` is the source. Open it in Icon Composer (part of Xcode). Every shape is a
  separate SVG in `Assets/`, drawn in plain white; color, opacity and glass are set in Icon Composer.
- `VirtualSpeakers.icns` is compiled from it, for what takes no `.icon`: the driver, which has it in
  its bundle, and apps on macOS before 26. It is tracked so that the build does not depend on the
  version of Xcode.
- The build compiles the source once more for the app, into `Assets.car`, which macOS 26 and later use.
- `preview.png` shows its default look.
- `alternatives/` holds two proposals that were not chosen. `overview.png` there shows all three.

After changing the source, compile it again and copy the result here:

```bash
mkdir -p build/icon && actool design/icons/VirtualSpeakers.icon --compile build/icon --app-icon VirtualSpeakers --platform macosx --minimum-deployment-target 12.0 --output-partial-info-plist build/icon/partial.plist && cp build/icon/VirtualSpeakers.icns design/icons/
```

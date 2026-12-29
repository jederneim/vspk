# Draft of SPEC 13 for the new design of the app

The result of study S3. The user chose this design on 2026-12-29 out of three and tried it as a prototype. M15 implements
it and moves the text under "Text for SPEC 13" into `docs/SPEC.md`; then this file goes. The pictures show the
prototype on macOS 27, with invented devices, levels and latencies.

| | Light | Dark |
|---|---|---|
| Speakers | ![](speakers-light.png) | ![](speakers-dark.png) |
| Output | ![](output-light.png) | ![](output-dark.png) |
| Operation | ![](operation-light.png) | ![](operation-dark.png) |

| A pair is being moved | Plain stereo is chosen | The smallest window, 440 x 360 |
|---|---|---|
| ![](speakers-moving.png) | ![](speakers-stereo.png) | ![](speakers-smallest.png) |

## Text for SPEC 13

These items replace those of the same names, and "Speakers" replaces "Rendering" and "Angles". The others (output, operating
mode, changes, failures, messages, licenses, icon) stay as they are in SPEC 13, with what M12 adds to them.

- The window fits a small screen: what the router does now is always at the top, and the rest is in three **tabs**: "Output"
  (the device, binaural or plain stereo, the level meters), "Speakers" (the HRTF and all that belongs to it) and
  "Operation" (the operating mode and the buffer). The menu View has them too, with Command-1 to Command-3. A tab whose change was
  refused while another one is shown gets a warning sign. The window opens with 580 x 660, in which the whole tab "Speakers" can be
  seen, and can be made as small as 440 x 360, where the tabs scroll.
- **Play as**, in "Output", since it depends on what is connected there: binaural for headphones or plain stereo for
  loudspeakers, each with a sentence. If the router plays something else than was chosen, the app says so here.
- **Speakers** is one box, because all in it belongs to the HRTF at its top: the angles and the room change
  with it, and a sentence says that each HRTF keeps its own. From top to bottom:
  - the HRTF, as a pop-up menu, and beside it a menu "…" with "Import…" and "Remove…". An imported HRTF gets the name of its file,
    with a number if there is one of that name, and is chosen at once. Removing asks first, and says that the angles and the
    room go too; if it was in use, the shipped one takes its place. The shipped one cannot be removed.
  - the view from above, and beside it the numbers (both below)
  - the amount of room
  - With plain stereo, all of this is dimmed and cannot be used. A line above says why, with a button "Use Binaural".
- **View from above**: the listener in the middle, looking up, and the seven speakers on a circle around them.
  - Dragging a speaker moves its partner on the other side too, in whole degrees. It does not jump to the pointer when it is
    taken hold of, and beyond the end of its range it stays at that end, also if the pointer goes past 0 or 180°.
  - The ranges are drawn on the circle as bands, with gaps where two meet. Those of the pair under the pointer, being dragged, or
    with the keyboard focus are strong, its speakers have the accent color, and its angle is shown in the listener's head.
    Beside the speakers there would be no room for it at 5 and 175°.
  - C stands at 0° and cannot be moved. LFE has no direction: it is a plain square inside the circle, to the left behind the
    listener. Straight behind would look like a direction.
  - Each speaker glows with the level of its channel, larger and stronger the louder it is, red above 0 dB. That shows where
    the sound is; how loud it is can be read from the meters in "Output".
  - A speaker that was clicked, or reached with the tab key, is moved by the arrow keys, 1° each, **to where the arrow
    points** on the screen: on the left side, the left arrow makes the front angle larger, on the right side smaller. The side
    speakers take only up and down, because left and right would turn around at 90°.
- **Numbers**: for front, side and rear a field, also with decimals, a stepper of 1°, and the range below. "Reset" sets the
  three angles back to their defaults, and nothing else. It is off while they have them. The reset is one change, and so are changes of several
  pairs that are under way together.
- **Buffer**, in "Operation": "Low latency", "Standard" and "Stable", each with a sentence that says whom it suits, and
  with the whole latency it gives with the present output. A sentence says that a change interrupts the sound for a
  moment.
- **State**: what the router does now, rate and latency, the last error in plain words. A **level meter for each of the 8
  channels**, in "Output", so that one can see which speakers an app uses. They show the ring, before volume and rendering, from -60 to 0 dB, red
  above that; they rise at once and fall by 40 dB per second. The glow in "Speakers" follows the same values. Levels are asked for only
  while the window can be seen.
- Usable with the keyboard and VoiceOver; every control has a label. In the view from above VoiceOver finds one slider for each
  pair, "Angle of the front speakers", with steps of 1° (F-124). The drawings, C and LFE are hidden from it, and
  so are the steppers, which would say the same again; the fields are not.

## Decided by the user

- The tab "Speakers" as the settings of the chosen HRTF. Not chosen: a list of the HRTFs beside a smaller circle, and one page with
  the output, a large circle and the HRTF together.
- Levels in both places: the glow in the circle and the meters.
- The arrow keys move a speaker to where they point, not simply up for larger.
- LFE to the left behind the listener. In front, where a subwoofer usually stands, it is too crowded.
- "Import…" and "Remove…" in the menu "…". It does not explain itself at first sight, which is acceptable for something so rarely used.

## Open for M15

- **Latencies of the three steps.** The 26, 32 and 55 ms in the pictures are invented; the steps come from S1 and M13. The app
  needs the latency of the two steps that are not in use, which the control protocol does not give yet.
- **Speaker setup of Audio MIDI Setup.** The design works without it. By what S2 has found so far, players mix down to
  that setup before Virtual Speakers gets the sound, so at most a hint fits, "Audio MIDI Setup is not set to 7.1 Rear Surround",
  at the top of "Output". The prototype can also draw the speakers that are left out with dashed lines; the user has not decided on
  either.
- **Where messages appear.** The model puts a refused change of binaural or plain stereo with those of the HRTF. It belongs to
  "Output" now, and the buffer to "Operation".
- **To test on macOS 12**, where the prototype has not run: focus and arrow keys in the view from above, also after a click;
  VoiceOver with the sliders that stand for the speakers. The tab key and VoiceOver itself were not tried on macOS 27 either, only
  what the app gives to VoiceOver. With "Keyboard navigation" off, as it is by default, the
  numbers are the way for the keyboard (F-131).
- **The pointer.** The prototype pushes and pops the open hand; make sure that it does not stay when the tab changes meanwhile.
- **Tests** for the arithmetic of the view: pointer to angle, beyond the ends, the direction of the arrow keys.
- **Another change of the HRTF.** Every change names the HRTF whose values were shown (M12). That must also hold while a speaker is being
  dragged.

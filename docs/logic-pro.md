# Using with Logic Pro

Tested with Logic Pro 12.0.1 on macOS 15.7.5 (M3 Pro). The screenshots show the German Logic interface; the English menu names are given in the text.

## Select the device

Logic Pro → Settings → Audio → Devices: choose **hn Audio 8 DJ** as output and input device.

<img src="assets/logicpro-audiosettings.jpeg" width="640" alt="Logic Pro audio settings with hn Audio 8 DJ selected as output device">

The I/O buffer size sets the latency Logic reports; the screenshot shows 12.3 ms round trip at 128 samples with the driver's default `low` profile. Smaller buffers lower it further; if you hear dropouts, raise the buffer first, then try a safer driver profile ([details](cli.md#latency-profiles)).

## Outputs and inputs

The driver names its channels after the device's sockets. Depending on where you are, Logic shows either these names (for example **Out A L/R** in I/O Assignments) or its own numbering (for example **Output 3-4** on a channel strip, **Input 1-2** on a track):

| Socket | Driver name | Logic numbering |
|---|---|---|
| Output A | Out A L/R | Output 1-2 |
| Output B | Out B L/R | Output 3-4 |
| Output C | Out C L/R | Output 5-6 |
| Output D | Out D L/R | Output 7-8 |
| Input A | In A L/R | Input 1-2 |
| Input B | In B L/R | Input 3-4 |
| Input C | In C L/R | Input 5-6 |
| Input D | In D L/R | Input 7-8 |

Settings → Audio → I/O Assignments sets which pair is the stereo output:

<img src="assets/logicpro-audio-io-settings.jpeg" width="640" alt="Logic Pro I/O assignments listing Out A L/R to Out D L/R">

Single tracks or buses can go to Output 3-4, 5-6 or 7-8 (outputs B, C, D), for example to feed a DJ mixer's channels.

## MIDI

The MIDI ports appear as **hn Audio 8 DJ MIDI In** and **hn Audio 8 DJ MIDI Out** (or with the name you gave the device). Use them as MIDI input and output of a software or external instrument track. MIDI works without audio running.

## Tested

- All four stereo outputs (A–D) played from one project at the same time.
- MIDI out (channel 1) from one track to MIDI in of another track through a cable from MIDI OUT to MIDI IN.

<img src="assets/logicpro-audio-test-project.jpeg" width="640" alt="Logic Pro test project: tracks on outputs 1-2 to 7-8 and MIDI tracks on hn Audio 8 DJ MIDI Out">

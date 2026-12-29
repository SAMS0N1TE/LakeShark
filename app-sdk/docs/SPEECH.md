# Spoken alerts

API 2.23 adds two calls for apps. Existing calls to `lap_say(text)` and `lap_say_stop()` still use the board's speech worker. Use plain English text for the card voices. The reader expands numbers, units and call signs before synthesis. `lap_say(text)` copies up to 4095 bytes into one queue entry. It returns false if the queue is full, the copy fails or the text is too long. Send a paragraph in one call so another message cannot interrupt it between sentences. Use `lap_say_stop()` to discard pending speech and its buffered audio. Live receiver audio stops the current request.

`lap_say_voice(out, capacity)` copies the selected voice ID. Give it a buffer of at least 17 bytes. When the card is missing, the selected ID stays saved and the last built-in voice speaks.

`lap_say_ranked(text, rank)` offers a local announcement of up to 191 bytes. Turn on SETTINGS > SOUND > VOICE > SPOKEN ALERTS > APP ALERTS to hear it. The setting starts off. A true result means the worker accepted the request. Repeats, mute and disabled alerts return false. Live radio has priority. Among waiting alerts, urgent goes first. Low, normal and urgent alerts expire after 10, 30 and 120 seconds respectively.

```c
char id[17];
if (lap_say_voice(id, sizeof id)) {
    lap_say_ranked("New signal on 154.430 MHz.", LAP_SAY_NORMAL);
}
```

Use LAP_SAY_LOW for routine updates and LAP_SAY_URGENT for time-sensitive warnings. Avoid sending private messages or credentials. The host logs accepted speech without playing it. Set LSSIM_APP_ALERTS=1 and LSSIM_VOICE=cockpit to exercise the app callbacks.
## Card voices

Use one file per voice in `/lakeshark/packs` on the card. Use lowercase letters, numbers and hyphens in an ID of up to 16 characters. The picker pages through the four built-ins and up to twelve card entries. Names that match the built-ins are reserved. For a DATA pack, the same bytes can use the installer's `<id>.bin` name. A standalone `<id>.lsv` takes precedence. Keep just one copy.

Choose a voice in SETTINGS > SOUND > VOICE. The choice applies to the next utterance, including existing apps that use `lap_say`. The board remembers the selected ID and the last built-in voice separately. The initial selection is `cockpit.lsv`. An explicit built-in choice survives a restart. Glitch is the initial fallback. CLEAR is optional for built-ins and automatic for card voices.

Open VOICE, tap a name to select it, then PLAY to hear a preview or STOP to cut it short. The preview respects mute. Swipe sideways or use PREV and NEXT for another page. BACK returns to the levels and the ADS-B, mesh and spoken alert settings. The two levels are TTS for speech and VOL for the speaker. Tap the middle of a level to enter a value.

GPS fix, track recording, low battery and weather announcements start off. SPOKEN ALERTS has a separate switch for each. A fix must change for three successive observations. Battery alerts use 15 and 5 percent and rearm with external power or recovery to 20 percent. Weather uses the receiver's current SAME notices and skips tests and expired alerts.

The player validates length, section boundaries and a CRC32 before it gives the model to the synthesizer. A CRC detects damage. Only use models from a trusted source. A missing file, failed check, unavailable module or insufficient model memory sends the text to the last built-in voice. The saved choice stays in place. The worker checks file size and modification time on reuse. If you replace a file with the same size and timestamp, allow ten idle seconds for it to close or switch away and speak before switching back.

The voice and words modules must match the firmware. On the CoreP4X small-module profile the player is part of the main image. Modules load in the background, so very early speech can use the built-in voice. After a pause the worker releases the model and word buffers. The player can save repeated speech to `said.bin` on the card, up to 64 clips of 8.2 seconds. Treat the card as containing audio, including repeated messages. You can remove this cache with the board off.

### Make a file locally

With a compatible LSNV model, names network and word list already on disk, run the following command in the repository root. Supply files you have permission to use. The script does no networking.

```text
python app-sdk/voice/pack_voice.py model.nv names.lsg words.lsw out
```

The script writes four self-contained files. Cockpit uses the supplied model at its original pitch and speed. Robot runs a vocoder and comb filter. Emergency narrows the speech band and adds compression and a short loudspeaker echo. Neither style plays alert tones. Male lowers pitch and lengthens the modeled vocal tract of the same voice. The LSV1 file starts with four magic bytes and three little-endian 32-bit lengths for the model, names and words. Those sections follow in that order. A zero-terminated ASCII style and a little-endian CRC32 of all preceding bytes finish the file. The maximum size is 4 MiB. Keep model weights and word data outside the firmware repository.

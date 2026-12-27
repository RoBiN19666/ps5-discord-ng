# Discord interface sounds

These four cues are the original Discord client notification sounds, converted
to raw 48 kHz stereo signed 16-bit PCM for playback on the PS5 through
`sceAudioOut`.

| PS5 cue | Discord asset | Original MP3 SHA-256 |
| --- | --- | --- |
| `user_join.pcm` | [user_join](https://discord.com/assets/b135ff6c8e091b43.mp3) | `d30746caf3e4675ae0d822d51461a9ad24832afa1e20179c3c2fc7b50b911a26` |
| `user_leave.pcm` | [user_leave](https://discord.com/assets/7b9a183742515fc2.mp3) | `9fd71c2d8112c82a7fb316602bb1645bc65f5edfa260110bbaae80090fbe9df0` |
| `stream_started.pcm` | [stream_started](https://discord.com/assets/abe52a3c92953edb.mp3) | `b5cb29d5d5cc0e8e22fa014bac4a1c2d601f6890ae6db1c18d4b6310283a3271` |
| `stream_ended.pcm` | [stream_ended](https://discord.com/assets/cbff07b5a83e0321.mp3) | `a724e183167405783122b997def6b3e6f53020957031224b27c434d6df8ef75f` |

`discord_notify.png` is derived from the Discord desktop application icon and
is used as the icon of the native PS5 notification.

The audio assets are the property of Discord, Inc. They are not covered by this
repository's MIT license; they are bundled only for compatibility with the
Discord client. The notification icon is the Discord logo and is likewise a
trademark/asset of Discord, Inc.

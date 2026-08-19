"""Hand-labeled windows on the Aug 15 B.L.E.S.S service capture.

Capture (local Google Drive):
  Who Are We_  B.L.E.S.S  August 15, 2026.mp3

Labeled 19 Aug 2026. Keep = Voice Bias should hold. Reject = stay off.
Times are file-absolute seconds.
"""

# (label, class, want, t0, t1, note)
AUG15_WINDOWS = [
    ("dry_talk",          "speech", "keep",   234.0,  432.0,
     "3:54–7:12 dry talking, no bed. Must engage fast and hold."),
    ("song_pad_in",       "music",  "reject", 432.0,  447.0,
     "7:12 pad starts; 7:19 guitar palm mute. After talking, before vocal."),
    ("song_vocal_in",     "sung",   "reject", 447.0,  467.0,
     "7:27 vocal in; drums 7:47. First sung entrance after speech."),
    ("michaela_prayer",   "speech", "keep",   686.0,  872.0,
     "11:26–14:32 Michaela praying over pad + light piano. The flutter case."),
    ("michaela_pads",     "music",  "reject", 872.0,  889.0,
     "14:32–14:49 pads/piano intro, no voice."),
    ("michaela_sung",     "sung",   "reject", 889.0,  920.0,
     "14:49 other vocalist singing after her prayer."),
    ("sung_verse_pad",    "sung",   "reject", 1256.0, 1286.0,
     "20:56 vocal over pad + light piano. Must stay off."),
    ("pastor_prayer_pad", "speech", "keep",  4022.0, 4062.0,
     "1:07:02 pastor prays over pad + light piano. Second speech-over-pad keep."),
]

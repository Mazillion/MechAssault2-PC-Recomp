"""1.2.8: when the live link to the Scenario Editor closes, the game's own sound fade is cleared, whatever the link's last poll saw.
A quick Back to the game and exit of the editor could end the poll before it turned the sound back on (second read of 1.2.8).
Reads the source (no game build needed).

    python -B tests\\installer\\test_editor_sound_128.py
"""
import os, sys, unittest
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402,F401  (never the real %LOCALAPPDATA%\MechAssault2)

REPO = Path(__file__).resolve().parents[2]
SCN = (REPO / 'kit' / 'source' / 'game' / 'src' / 'scenario' / 'ma2_scenario.c').read_text(encoding='utf-8', errors='replace')


class LiveCloseClearsTheFade(unittest.TestCase):
    def test_live_close_turns_the_game_sound_back_on(self):
        body = SCN[SCN.index('static void live_close(void)'):]
        body = body[:body.index('\n}')]
        self.assertIn('ma2_scn_audio_mute_process(0);', body)
        self.assertLess(body.index('UnmapViewOfFile(g_live)'), body.index('ma2_scn_audio_mute_process(0);'))   # after the poll ended


if __name__ == '__main__':
    unittest.main()

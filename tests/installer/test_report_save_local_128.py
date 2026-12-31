"""1.2.8: the in-game report page's "Save" never sends. The game asks the helper whether it can send (15 s); when that
answer is late or no, the button reads Save, but the game always ran the helper in --game mode, which uploads whenever the
build has a relay address. Now the game captures what the button said when pressed and passes --game-save unless it said
Send, and the helper's --game-save never uploads. Reads both sources (no helper or game build needed).

    python -B tests\\installer\\test_report_save_local_128.py
"""
import os, re, sys, unittest
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402,F401  (never the real %LOCALAPPDATA%\MechAssault2)

REPO = Path(__file__).resolve().parents[2]
REPORT_C = (REPO / 'report-helper' / 'report.c').read_text(encoding='utf-8', errors='replace')
GAME = (REPO / 'kit' / 'source' / 'game' / 'src' / 'pc_native_settings.cpp').read_text(encoding='utf-8', errors='replace')


class SaveStaysLocal(unittest.TestCase):
    def test_helper_game_save_never_uploads(self):
        self.assertRegex(REPORT_C, r'L"--game-save"\)\)\s*game\s*=\s*2;')
        self.assertRegex(REPORT_C, r'run_game_mode\(text_file, result_file, game == 1\)')
        body = REPORT_C[REPORT_C.index('static int run_game_mode('):]
        body = body[:body.index('\n}\n')]
        self.assertRegex(body, r'run_report\(send_it && g_relay\[0\] != 0,')
        self.assertNotRegex(body, r'run_report\(g_relay\[0\] != 0,')

    def test_game_passes_save_unless_button_said_send(self):
        self.assertIn('report_words_send=report_can_send!=0;', GAME)   # the same condition as the button's label below
        self.assertRegex(GAME, r'report_words_send\?L"--game":L"--game-save"')
        self.assertNotIn('args=L"--game --kind manual', GAME)
        # the button's label and the decision use the same flag
        self.assertIn('report_can_send==0?MA2_T_REPORT_SAVE:MA2_T_REPORT_SEND', GAME)


if __name__ == '__main__':
    unittest.main()

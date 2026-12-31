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
        self.assertIn('report_words_send=report_shown_send==1;', GAME)  # the label as last drawn, not a fresh read of the check
        self.assertNotIn('report_words_send=report_can_send', GAME)
        self.assertRegex(GAME, r'report_words_send\?L"--game":L"--game-save"')
        self.assertNotIn('args=L"--game --kind manual', GAME)
        # the drawn label records itself; Save until a label saying Send was drawn
        self.assertIn('const bool send=report_can_send!=0;report_shown_send=send?1:0;', GAME)
        self.assertIn('ma2_text(send?MA2_T_REPORT_SEND:MA2_T_REPORT_SAVE)', GAME)
        self.assertIn('static std::atomic<int> report_shown_send{0};', GAME)

    def test_only_a_left_click_confirms_on_the_report_page(self):
        # 1.2.8 (second read): a right, middle or side click on Send confirmed it too; 2.0 takes only the left button there.
        self.assertIn('if(e.type!=WM_MOUSEMOVE&&(page!=5||e.type==WM_LBUTTONDOWN))', GAME)
        self.assertNotIn('if(e.type!=WM_MOUSEMOVE)result=activate(', GAME)

    def test_one_capability_check_at_a_time(self):
        # 1.2.8 (second read): reopening the page during a check started a second one, whose late "yes" could turn a drawn Save into
        # a send. Only one runs; it clears the flag when done, and a thread that can't start clears it too.
        self.assertIn('report_probing.compare_exchange_strong(idle,true)', GAME)
        self.assertEqual(GAME.count('CreateThread(nullptr,0,report_probe_thread'), 1)
        probe = GAME[GAME.index('static DWORD WINAPI report_probe_thread('):]
        probe = probe[:probe.index('\n}')]
        self.assertIn('report_probing=false;', probe)
        self.assertIn('else{report_can_send=1;report_probing=false;}', GAME)


if __name__ == '__main__':
    unittest.main()

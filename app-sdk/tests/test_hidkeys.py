"""lap_hidkeys: shortcuts and text as keyboard reports."""
import unittest
import test_chart


class Hidkeys(test_chart.Chart):
    test_chart = None

    def test_hidkeys(self):
        self.run_c('test_hidkeys.c', 'lap_hidkeys.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

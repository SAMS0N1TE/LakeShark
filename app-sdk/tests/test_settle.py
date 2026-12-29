"""An app's own last session is waited for and never called another app."""
import unittest
import test_chart


class Settle(test_chart.Chart):
    test_chart = None

    def test_settle(self):
        self.run_c('test_settle.c', 'lap_listen.c', 'lap_rate.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

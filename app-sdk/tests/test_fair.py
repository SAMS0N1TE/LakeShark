"""lap_fair: chi-square against the tables, dice against counting them out."""
import unittest
import test_chart


class Fair(test_chart.Chart):
    test_chart = None

    def test_fair(self):
        self.run_c('test_fair.c', 'lap_fair.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

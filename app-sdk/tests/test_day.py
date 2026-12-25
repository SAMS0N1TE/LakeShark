"""lap_day: the day the way the board's owner writes it."""
import unittest
import test_chart


class Day(test_chart.Chart):
    test_chart = None

    def test_day(self):
        self.run_c('test_day.c', 'lap_day.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

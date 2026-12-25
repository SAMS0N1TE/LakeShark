"""lap_drops: when it broke, how long, and which part."""
import unittest
import test_chart


class Drops(test_chart.Chart):
    test_chart = None

    def test_drops(self):
        self.run_c('test_drops.c', 'lap_drops.c', 'lap_week.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

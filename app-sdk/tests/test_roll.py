"""lap_roll: who is new, here or away, and at which hours."""
import unittest
import test_chart


class Roll(test_chart.Chart):
    test_chart = None

    def test_roll(self):
        self.run_c('test_roll.c', 'lap_roll.c', 'lap_week.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

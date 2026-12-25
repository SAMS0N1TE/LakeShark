"""lap_held: what was pressed, when and how long."""
import unittest
import test_chart


class Held(test_chart.Chart):
    test_chart = None

    def test_held(self):
        self.run_c('test_held.c', 'lap_held.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

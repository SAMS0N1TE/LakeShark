"""lap_lanes: a tone lands where it is, at the level it has."""
import unittest
import test_chart


class Lanes(test_chart.Chart):
    test_chart = None

    def test_lanes(self):
        self.run_c('test_lanes.c', 'lap_lanes.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

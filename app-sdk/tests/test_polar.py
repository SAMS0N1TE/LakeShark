"""lap_polar: a tone lands where it is, at the level it has."""
import unittest
import test_chart


class Polar(test_chart.Chart):
    test_chart = None

    def test_polar(self):
        self.run_c('test_polar.c', 'lap_polar.c', 'lap_plot.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

"""lap_plot: dots where the numbers say, nothing outside its area."""
import unittest
import test_chart


class Plot(test_chart.Chart):
    test_chart = None

    def test_plot(self):
        self.run_c('test_plot.c', 'lap_plot.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

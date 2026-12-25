"""lap_trail: the largest of each slot, folded when full, holes kept."""
import unittest
import test_chart


class Trail(test_chart.Chart):
    test_chart = None

    def test_trail(self):
        self.run_c('test_trail.c', 'lap_trail.c', 'lap_plot.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

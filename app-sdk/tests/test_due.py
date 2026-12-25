"""lap_due: who comes again, how often, and no period for times thrown at random."""
import unittest
import test_chart


class Due(test_chart.Chart):
    test_chart = None

    def test_due(self):
        self.run_c('test_due.c', 'lap_due.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

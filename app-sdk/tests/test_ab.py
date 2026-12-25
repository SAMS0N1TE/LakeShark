"""lap_ab: how often it calls a difference that is none, and misses one that is."""
import unittest
import test_chart


class Ab(test_chart.Chart):
    test_chart = None

    def test_ab(self):
        self.run_c('test_ab.c', 'lap_ab.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

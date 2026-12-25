"""lap_alive: which channels of a list are alive."""
import unittest
import test_chart


class Alive(test_chart.Chart):
    test_chart = None

    def test_alive(self):
        self.run_c('test_alive.c', 'lap_alive.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

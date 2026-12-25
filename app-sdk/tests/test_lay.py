"""lap_lay: what the bytes of packets mean."""
import unittest
import test_chart


class Lay(test_chart.Chart):
    test_chart = None

    def test_lay(self):
        self.run_c('test_lay.c', 'lap_lay.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

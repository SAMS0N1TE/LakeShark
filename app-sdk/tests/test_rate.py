"""lap_rate: what an app asks for is a rate the radio has."""
import unittest
import test_chart


class Rate(test_chart.Chart):
    test_chart = None

    def test_rate(self):
        self.run_c('test_rate.c', 'lap_rate.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

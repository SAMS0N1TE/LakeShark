"""lap_bthome: sensor values in an advertisement."""
import unittest
import test_chart


class Bthome(test_chart.Chart):
    test_chart = None

    def test_bthome(self):
        self.run_c('test_bthome.c', 'lap_bthome.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

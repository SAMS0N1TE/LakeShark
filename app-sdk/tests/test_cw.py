"""lap_cw: Morse in noise, several stations at once, a repeater's call, and no letters where there is no Morse."""
import unittest
import test_chart


class Cw(test_chart.Chart):
    test_chart = None

    def test_cw(self):
        self.run_c('test_cw.c', 'lap_cw.c', 'lap_fft.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

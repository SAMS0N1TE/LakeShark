"""lap_fft: a tone lands where it is, at the level it has."""
import unittest
import test_chart


class Fft(test_chart.Chart):
    test_chart = None

    def test_fft(self):
        self.run_c('test_fft.c', 'lap_fft.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

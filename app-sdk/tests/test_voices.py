"""lap_voices and lap_wave: sounds that start at once, and what they look like."""
import unittest
import test_chart


class Voices(test_chart.Chart):
    test_chart = None

    def test_voices(self):
        self.run_c('test_voices.c', 'lap_voices.c', 'lap_wave.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

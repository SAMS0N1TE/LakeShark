"""lap_beat: a tone lands where it is, at the level it has."""
import unittest
import test_chart


class Beat(test_chart.Chart):
    test_chart = None

    def test_beat(self):
        self.run_c('test_beat.c', 'lap_beat.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

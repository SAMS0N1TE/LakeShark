"""lap_quiet and lap_when: what is new against the quiet, and when it happened."""
import unittest
import test_chart


class Quiet(test_chart.Chart):
    test_chart = None

    def test_quiet(self):
        self.run_c('test_quiet.c', 'lap_quiet.c', 'lap_when.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

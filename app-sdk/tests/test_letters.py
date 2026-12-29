"""lap_letters: every figure can be told from every other."""
import unittest
import test_chart


class Letters(test_chart.Chart):
    test_chart = None

    def test_letters(self):
        self.run_c('test_letters.c', 'lap_letters.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

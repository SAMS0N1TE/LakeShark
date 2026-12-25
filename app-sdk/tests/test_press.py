"""lap_press: two presses of a remote, compared."""
import unittest
import test_chart


class Press(test_chart.Chart):
    test_chart = None

    def test_press(self):
        self.run_c('test_press.c', 'lap_press.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

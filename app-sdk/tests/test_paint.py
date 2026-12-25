"""lap_paint: a picture for lap_image that is never written outside of."""
import unittest
import test_chart


class Paint(test_chart.Chart):
    test_chart = None

    def test_paint(self):
        self.run_c('test_paint.c', 'lap_paint.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

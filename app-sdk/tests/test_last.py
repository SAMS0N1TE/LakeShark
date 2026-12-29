"""lap_last: last time's table belongs to its setting and always has its age."""
import unittest
import test_chart


class Last(test_chart.Chart):
    test_chart = None

    def test_last(self):
        self.run_c('test_last.c', 'lap_last.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

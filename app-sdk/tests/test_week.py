"""lap_week: what is usual at this hour, and only after enough days."""
import unittest
import test_chart


class Week(test_chart.Chart):
    test_chart = None

    def test_week(self):
        self.run_c('test_week.c', 'lap_week.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

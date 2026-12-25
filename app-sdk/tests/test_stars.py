"""lap_stars: sun, moon and stars against the board's sun and two eclipses."""
import unittest
import test_chart


class Stars(test_chart.Chart):
    test_chart = None

    def test_stars(self):
        self.run_c('test_stars.c', 'lap_stars.c', '../../components/apps/tui/ls_sun.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

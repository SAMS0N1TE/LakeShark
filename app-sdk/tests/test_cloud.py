"""lap_cloud and lap_film: how often each level was there, and a sitting that folds."""
import unittest
import test_chart


class Cloud(test_chart.Chart):
    test_chart = None

    def test_cloud(self):
        self.run_c('test_cloud.c', 'lap_cloud.c', 'lap_film.c', 'lap_plot.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

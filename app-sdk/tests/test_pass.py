"""lap_pass: a satellite's pass out of made-up Doppler readings, against an orbit worked out in space."""
import unittest
import test_chart


class Pass(test_chart.Chart):
    test_chart = None

    def test_pass(self):
        self.run_c('test_pass.c', 'lap_pass.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

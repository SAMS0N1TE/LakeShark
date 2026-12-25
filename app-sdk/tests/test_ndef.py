"""lap_ndef: tags in words and back."""
import unittest
import test_chart


class Ndef(test_chart.Chart):
    test_chart = None

    def test_ndef(self):
        self.run_c('test_ndef.c', 'lap_ndef.c')


del test_chart.Chart

if __name__ == '__main__':
    unittest.main()

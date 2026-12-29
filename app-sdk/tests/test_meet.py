"""lap_pack, lap_glide and lap_meet over a network that delays and loses."""
import unittest

import test_chart


class Meet(test_chart.Chart):
    def test_chart(self):
        self.run_c('test_meet.c', 'lap_meet.c', 'lap_glide.c', 'lap_pack.c', 'lap_crypt.c', '../../components/apps/tui/lap3d/l3_math.c')


if __name__ == '__main__':
    unittest.main()

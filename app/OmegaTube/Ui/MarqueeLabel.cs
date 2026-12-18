using System;
using Tizen.NUI;
using Tizen.NUI.BaseComponents;

namespace OmegaTube.Ui
{
    // One line of text in a box of a fixed size, cut with an ellipsis when it is longer. Started (its card is
    // focused), a longer text is replaced by the same text at its full width that scrolls right to left: still for
    // a second, a slow scroll to its end, two seconds there, then again from the start. A text that fits stays put.
    public class MarqueeLabel : View
    {
        private const int StartMs = 1000, EndMs = 2000;   // still before the scroll, and at its end
        private const int PxPerSec = 70;
        private const float EndGap = 6f;                   // the scroll ends this far past the last character

        private readonly float pixelSize;
        private readonly TextLabel label;   // the cut text, shown while still
        private TextLabel scroller;         // the full text, made (and measured) on the first start, kept after
        private float overflow;
        private bool fits;                  // measured: nothing to scroll
        private bool active;                // started and not stopped since
        private Animation anim;

        public MarqueeLabel(string text, float pixelSize, Color color, int width, int height)
        {
            this.pixelSize = pixelSize;
            Size = new Size(width, height);
            ClippingMode = ClippingModeType.ClipChildren;
            label = Widgets.Label(text, pixelSize, color, width, height);
            label.VerticalAlignment = VerticalAlignment.Center;   // like the scroller: no jump when they swap
            Add(label);
        }

        public string Text
        {
            get => label.Text;
            set
            {
                if (label.Text == value)
                {
                    return;
                }
                label.Text = value;
                Drop();   // measured for the old text
            }
        }

        public Color TextColor
        {
            set
            {
                label.TextColor = value;
                if (scroller != null)
                {
                    scroller.TextColor = value;
                }
            }
        }

        public void Start()
        {
            active = true;
            if (fits)
            {
                return;
            }
            if (scroller == null)
            {
                TextLabel s = Widgets.Label(label.Text, pixelSize, label.TextColor);
                s.HeightResizePolicy = ResizePolicyType.Fixed;
                s.SizeHeight = SizeHeight;
                s.VerticalAlignment = VerticalAlignment.Center;
                Add(s);
                float over = 0f;
                try
                {
                    over = s.NaturalSize2D.Width - SizeWidth;
                }
                catch (Exception)
                {
                }
                if (over <= 2f)
                {
                    Remove(s);
                    s.Dispose();
                    fits = true;
                    return;
                }
                s.Hide();
                scroller = s;
                overflow = over;
            }
            int move = (int)(overflow / PxPerSec * 1000f);
            label.Hide();
            scroller.PositionX = 0;
            scroller.Show();
            anim?.Stop();
            anim = new Animation(StartMs + move + EndMs) { Looping = true };
            anim.AnimateTo(scroller, "PositionX", -(overflow + EndGap), StartMs, StartMs + move, Widgets.Linear);
            anim.Play();
        }

        public void Stop()
        {
            active = false;
            anim?.Stop();
            anim = null;
            if (scroller != null)
            {
                scroller.Hide();
                scroller.PositionX = 0;
                label.Show();
            }
        }

        private void Drop()
        {
            bool restart = active;
            Stop();
            if (scroller != null)
            {
                Remove(scroller);
                scroller.Dispose();
                scroller = null;
            }
            fits = false;
            if (restart)
            {
                Start();
            }
        }
    }
}

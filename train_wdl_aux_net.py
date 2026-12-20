MFWD_MAGIC = 0x4D465744  # "MFWD": WDL + 4 Auxiliary Heads (hp_diff, card_diff, key_diff, turns_left)

class SpatialWDLAuxNet(nn.Module):
    def __init__(self, drop=0.10):
        super().__init__()
        self.proj = nn.Conv2d(GRID_C, CONV_CH, kernel_size=1, bias=True)
        self.ln_proj = nn.LayerNorm(CONV_CH)
        self.conv1 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln1 = nn.LayerNorm(CONV_CH)
        self.conv2 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln2 = nn.LayerNorm(CONV_CH)
        self.conv3 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln3 = nn.LayerNorm(CONV_CH)
        self.conv_red = nn.Conv2d(CONV_CH, REDUCE_CH, kernel_size=1, bias=True)

        self.fc1 = nn.Linear(MLP_IN, FC1_DIM)
        self.ln_fc1 = nn.LayerNorm(FC1_DIM)
        self.fc2 = nn.Linear(FC1_DIM, FC2_DIM)
        self.ln_fc2 = nn.LayerNorm(FC2_DIM)

        # WDL 3-class head: [Win, Draw, Loss] -> draw contempt moves out of labels & into search!
        self.wdl_out = nn.Linear(FC2_DIM, 3)
        # Auxiliary heads teach the trunk MageFight mechanics 5-10x faster with ZERO hardcoded eval:
        # [final_hp_diff/30, final_card_diff/30, final_key_diff/17, turns_remaining/34]
        self.aux_out = nn.Linear(FC2_DIM, 4)

        self.pol_tile = nn.Conv2d(CONV_CH, POL_K, kernel_size=1, bias=True)
        self.pol_card = nn.Linear(FC2_DIM, (POL_CARDS + 1) * POL_K)
        self.pol_spec = nn.Linear(FC2_DIM, 3)
        self.pol_draft = nn.Linear(FC2_DIM, POL_CARDS)
        self.drop = nn.Dropout(drop)

    def forward(self, x):
        b = x.size(0)
        xg = x[:, :GRID_FLAT].view(b, GRID_H, GRID_W, GRID_C).permute(0, 3, 1, 2)
        h = torch.relu(self.ln_proj(self.proj(xg).permute(0, 2, 3, 1)))
        for conv, ln in ((self.conv1, self.ln1), (self.conv2, self.ln2), (self.conv3, self.ln3)):
            hn = conv(h.permute(0, 3, 1, 2)).permute(0, 2, 3, 1)
            h = torch.relu(ln(hn) + h)
        h_nchw = h.permute(0, 3, 1, 2)

        red = torch.relu(self.conv_red(h_nchw)).permute(0, 2, 3, 1).contiguous().view(b, -1)
        feat = torch.cat([red, h.mean(dim=(1, 2)), h.amax(dim=(1, 2)), x[:, GRID_FLAT:]], dim=1)
        f1 = self.drop(torch.relu(self.ln_fc1(self.fc1(feat))))
        f2 = torch.relu(self.ln_fc2(self.fc2(f1)))

        wdl_logits = self.wdl_out(f2)
        aux_pred = torch.tanh(self.aux_out(f2))

        tv = self.pol_tile(h_nchw)
        cv = self.pol_card(f2).view(b, POL_CARDS + 1, POL_K)
        move_l = torch.einsum("bk,bkhw->bhw", cv[:, POL_CARDS, :], tv).reshape(b, NUM_TILES)
        play_l = torch.einsum("bck,bkhw->bchw", cv[:, :POL_CARDS, :], tv).reshape(b, POL_CARDS * NUM_TILES)
        pol_logits = torch.cat([self.pol_spec(f2), move_l, play_l, self.pol_draft(f2)], dim=1)
        return wdl_logits, aux_pred, pol_logits

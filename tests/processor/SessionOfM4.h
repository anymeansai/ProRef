#pragma once

// A session as the build before the phase module saved it (the build of milestone 4): a reference
// in the first slot with its region's dynamics and width kept, and a whole match, EQ at 60 %,
// dynamics at 80 % and stereo at 90 %, all three on, Mastering, 48 kHz. With it 512 frames of what
// that build played from it. Written once by that build and never by hand; the tests that open it
// put a path of the machine they run on in the place of the slot's.

#include <juce_core/juce_core.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace m4session
{

/** The session's XML, as the plug-in wrote it. (In pieces: some compilers take no long literal.) */
inline juce::String text()
{
    static const char* const pieces[] =
    {
        R"~(<?xml version="1.0" encoding="UTF-8"?> <ProRefState stateVersion="3"><PARAM id="bypass" value="0.0"/><PARAM id="dynamics)~",
        R"~(Amount" value="80.0"/><PARAM id="dynamicsOn" value="1.0"/><PARAM id="latencyMode" value="0.0"/><PARAM id="levelMatch" va)~",
        R"~(lue="1.0"/><PARAM id="listenB" value="0.0"/><PARAM id="monitor" value="0.0"/><PARAM id="playMode" value="0.0"/><PARAM id)~",
        R"~(="referenceTrim" value="0.0"/><PARAM id="stereoAmount" value="90.0"/><PARAM id="stereoOn" value="1.0"/><PARAM id="toneAm)~",
        R"~(ount" value="60.0"/><PARAM id="toneHigh" value="20000.0"/><PARAM id="toneLow" value="20.0"/><PARAM id="toneOn" value="1.)~",
        R"~(0"/><PARAM id="toneSmooth" value="2.0"/><References active="0"><Slot index="0" path="/tmp/ProRefTests-174f5183ca19497f/r)~",
        R"~(eference.wav" name="reference" hash="1e11a3307fa88fc0954fc284cc1d16aa3f2edde888cd0806c2cf43e04cc29729" duration="20.0" r)~",
        R"~(egionStart="0.0" regionEnd="20.0" profileSeconds="20.0" integrated="-10.39795753343303" range="0.1641481812912495" trueP)~",
        R"~(eak="0.1889942325601622" spectrum="1536.fZun1Wp8mZup12p8tZOq1mp8lZ+n1+o8bZOl1Wo8TZ+j1Oo8RZuj1Go8RZuk1qo8eZ+n1ip8qZeq1+p8)~",
        R"~(wZOs1Kq8sZep1Sp8fZ+m16o8dZOm1eo8SZei1an89Yec1Sm83Yee1Sn8MZek1Ko8MZug1qm8tYOZ1Ol8iYeY12l82YOb16k8CYuH1Kg8GXeA1Wf8EXe80+c8)~",
        R"~(GWOr0GY82Uec0mW8aUuI0eO8mSe4zSM8LS+yz6K80ReuzmK82RetzuI8nQuTzSE8SQuSzuD8JQ+NzuE8RQeTzuC8VPOTzyB8fPOHze+7kOO3yu+7wOexyW67)~",
        R"~(qNejyK37JNeVy+17FM+Qy2z7XLuIySv70JOuxWs7iJuZxik7bHeDxyb7AG+mwGW71DOJwmO7bCetv+F7gAeKv686P+dpu246x89UuGz6c7NAu2v6H7t6tGt6)~",
        R"~(c6Nvtaq645dstyq6d5NetOp6H5detio6n5Netin6F5ddtSm6x4tatKk6e4dWtWk6K4NPtii6G4dKtSh6U3tCtie6p2dysqa6.2dnsWY6C1dVs2S6nz98rqL6)~",
        R"~(9xdiruE69vNDrK954tdgqS05prNAq2t5IqtlpGn5ioNSpei5gntBp2e5omN6oKc5GmNqo2X57kdUoyR5Fjt0neI5Egt8mS34Ybthled4nTtUjO035H9+fa32)~",
        R"~(u2ckzqI8eR+nz2G88QOhz+G8qQuWzqG8VRerzeJ8QRuxzGO8WSO.0eO8FSuiziH8MROlziJ8wRerz6H8PQOSzKC8WQuUzqD8uQebzaJ8ZReizyL8ETuD0KO8)~",
        R"~(ETe2zGK8HRuazqF8.ROhzaH8+QeNzuB8HROXz+C8mQejzqI8mRuszOI8tQegzOF8uQOLzqE8UQ+bzSD8QQuZz6H8FQuLzSA8OPuMz+77eOuiyG779M+dyW47)~",
        R"~(NMeVyK47CNuVyS37CM+Myyx7.MuAyaq7SKe+xqv7DMOHyyw71LOCyWt7yKOlxew7LLO+x2p7JL+pxmt7hJ+uxel79IOYx+j7.JuFxmg7vHeuwKh79G+zwWY7)~",
        R"~(sFOnw+W7SEOHwKQ7LCOivOK7DBeTvuB7u.OBv6+6j8daumy60796tqs6W69utqp6x4NZtSj6M49Otui613dFteg6o29AtCf6D3trsSb6N39msib6p2tFtia6)~",
        R"~(N2t2sOb6M2d7sea6F2tws6Z6q1Nrsia6H1tnsGZ6k1dmseX6D1NfsmT6P0dWsiR6pzdEseO6aytur+H6twdPruB64ud3qK652sNWqex56q9ypCq5epNgpih5)~",
        R"~(untEpWf5im9vo6a51l9loSY51kNcoCW55jtJoaP5mi9wniH5DgtBnG64Bct0lmj4wVN6j+A4SLN7gCL3D8cgcyB9dfuC3eA9tfOM3qC9+feQ3qD9PguU3eD9)~",
        R"~(2fuE3a+8fee72K.9ue+z2O68yde22+880euB3y.96e+H3+D9xgOZ3CD9sf+A3S.9he+v2K78Neev2S68pdul2K38ndet2S88fdOy2e98pfeE3q98GeOl2S58)~",
        R"~(Hduf2y28vde72O.90eO62q38pc+d2i18SceN2a18Tc+D2St8Ha+h12k8jYuW16j8sW+y0+b8+WO10CZ8WWer0SZ8xV+d0qb8ZVOV0qS8uTuR0eR8YTOM0GR8)~",
        R"~(vSuY0yT8NUO+zKO8PU+9zaO8iS+xzqK8tRuyz+P8NROZziF8cQeazyF8cPOUzKC8FP++yK87yO+uyO17xNutyW17wLu.y+t7NKOfxOq7wIeNxSe7DH+nwCZ7)~",
        R"~(eEOCw6R7FD+sviG7OAeRvO.7p+t1ue66t9ttuq56489auG26N89Pu6z6a89Yuqz617dIu+w6969HuOx6y6tGuOx6T7tDuSt6d691t+s6c6NutWq6859vt2q6)~",
        R"~(X59gten6H5dVt2k6939Ht2h6M3NBt+d6s1dis6X6f0NFsqQ6ty9qr+H6YwNMr2.6jutnqe25DsdOqOw5vqd4pCq5ap9dpCm5bo9QpGj52ndCp2f5wmN2oyb5)~",
        R"~(blteouU5Wj91nWG5zfNymK04AatFl6U4RRtiiim30Ddsemi2" overview="2000.pR0h+I6U9hztMMKTAKUr+cpLxF0pEcrXtdFqOgqSwRzqHkqVohEtPAc)~",
        R"~(a01zygYqQ5dTfiUqX8t2kTwKanBFrWQbZslDrU0JZ6ZjpDY5V4JUuU4qY.u0tJ46W2hymPELP05ik5nYZNCmfR4oWzNEmI0YUnVTjfkrW.Wlq8jqbhlDqG4r)~",
        R"~(QE6DziIrNhxirDM5OUtTqTc7Q4ZVtHE6bVhCtZ4nSoBznR06bchDoGo6V+hTtMILT9ZEs3bpT5hTrIk6Q7hzsYopS6F1qtI5RXBEgdkZXx9jhCAqbyRko2Pr)~",
        R"~(TtF0uBgaNkNDrzIbT9hDp7zaS7B1pX8YR5ZUrewHTYJ1vq4oYcNEygkqUJ5Cq8f5SIOUxe46VnNUrf8JQzlDu5.aSudjwIw5Pg9Cp7D6Rt9moPMpNsBDwi8p)~",
        R"~(XptEnNA6d2J0oF05NjB0tLcZPrFjrKIpRV5DpU0ZZ89TuU8aTIGkkQc3LA6GkLgITz5SlOQJU7Rjt7vaW.qTr+.YVw5DqR0aQ4pDuXgYVs5jtLYaU7VDuREa)~",
        R"~(RkNWfwQJSfljkPYqW9BTnMoKa5RDsLELRXJ0uPkZSyRlrLs6XxRkqGAKVzdTs2nqXAhUfI45exRjx306a4hFom06RBujqSsJT5BVtY4YVh1EtaIrX9BUrCA6)~",
        R"~(Q1NDtqobQ5RUfw8oRidlqvwpXnZUyUUbcqxDraUoUdpznzTZRPZzxM8YQwxTrFoKQdZCtWsaU0tCn+zXXbJFn+YKSsdiuGkKdZ1Uf8HoReZzoAIIYkNjtCsJ)~",
        R"~(SPGTvO4JSHqErP83R51Eo6vqSM1jsO84SlRFla4KOsBElIcIYM+zrOYKUwZjrXA6N7hEpAMLS69DqB4ZODWUwSgqZ5JTtoMKZaxzyPI6UiZEoi84SrZzqrYp)~",
        R"~(Q3x1rNEqP1tUtggqStBEtOYKV4hksJU5S0FjjiIJXOFFrco4XjRVkVk5eydlqLI6egtTwqQKS0B0pXcKTBK1t8zaVWFluOErWYlCmXEqTNlFnTM3VntkiaMp)~",
        R"~(ZapSqJ85QyxEhXM6T7tkqigKWsJzsI45SwVTrZAKQNGUuCoaRyVTf6EXWjZFook3QC+yqgIqaBCUpg84U0hkp9jKXn1jsOMqQpFzoT86P65imNgKVzJUpGEq)~",
        R"~(XdV0lP0IWwNmmPwIcxtDvNMISrlylPUKTcRkoXopPuV0qSU5VwhTrDAKSyVDvZUJQDB0iMAKdAtVr3EaQ2JTrW06b+BVthIqPW1TwJQ6NiBVqB8YQ7JTrMk5)~",
        R"~(Vq9Dn.I6OtNDmSs7eKWVndsoSyN0mKYKUjFTp.UJOwJDo+DqUjRjuG4aO4N0qJMqPvZDt3X6P8Bzt.sXdW92rWIpbjhFqZYYTvpUo13pa95koIYJY3FUl4L7)~",
        R"~(P3xkt23pTfdUtNIbUEWEqiIqVIF0fk8IOeVyrPcLWchTtKUHU5xytfAaMLlUrCsaV.+DpEg5WtpkqXU7W.i0rXUKO3djneEKVnVjsQcoQtFErN05TtB0wqsq)~",
        R"~(bRJzpdQqS4NTvOUKP7NDuxQrV+1ToIIKNnZTsG85YuVGsvo5a3NklDoYZvJ1rLU5PzdUwdU6SDCDoNApMt1zrH46T9VFuBYpR45EuGkpPJy2tukXSeNTfpkJ)~",
        R"~(WTZzrPIqSIlTqXULXLqFjRcZS4J0pWspPh9TsAkZU1xDpAAKVU1yp+EXYyZzp4bpWZBEuKsYT3ZDn.w4NuVlrBIaO15imYY6OoR0sH4ZQohEtM85Sq5ypxf3)~",
        R"~(NklTflwoZCNFkOUIYuZDsgELUotzraQ5Q6l1vKQKR0lTfNwZToJyqSY7PyB1nXcaQs9ypPEHXZxVhZkJR9VShcc6Uy1irSYJX2ZkvGEbXdxzxKk6OD2kuoo7)~",
        R"~(UDaDuPQ6QwVzltwZQpFFq3Q5Q.aljLYaRx5zsTAaPuFUqE46UphUp534UASUqWAaU7Bzq8DaSmhSrCMZSjlEtU0HSuV0xfkaVA+zpxQaS9ljrHcaS2BUrf85)~",
        R"~(P0R0qUg4SyFTscw6NEuTt4vKS9JWfrc3eFBzrs8IS2VVpVErY8ZzwcU6O5Vzr7z5Q4JDrQ05QwNDlKYqSsRDsUw5NE2TfJMpXBNzx+0JeCtlnCQJRTxDr9zJ)~",
        R"~(VyFUrWI7RxNlsDUKPrZkq4fJUqNzpWwKX1pUo3fHZzdGtFkaWmhEoPsbZItkqNUqSAKUtCgZMCODtAQ5RqZTqUELQ6F2sNw5NqZUrfcLUDxjo3UJXPBzynw4)~",
        R"~(TYVUoDs4RHeEsNU6N6tjmJcZVBS0t8zaOvNEtOMKRytDwLYqREKUhb44ej5GukwZOeZjq+sISe51rqTpQ69krW86XHWjuhQaPmpTozPoR.mDsFopO15jw0.p)~",
        R"~(XYhUf085YBO1saI6ZhpSo0LYWoRjnMErRftjn+PaZoBznIILQvhjtgMrR1hFrEIbPA9Eme4pRtJFsH8IUAOEnnwJaAiDpyzaWyNzrDsJU1REngU5NgBjtEoY)~",
        R"~(PFK1sWYLZhlzs5sHTYlEsHsKPcdxo8foN1tjqAcaTqxDsME6QpNDuHQra6NzoIcbSqx2tJc6RwZkwSwoUxZljjQ5Yw1jpL4pMAu0tZ0ocIyzqPMZT9R0qD4Y)~",
        R"~(T.KjtNA7SZBzlccJRIm0lxL7QBlEs+U4UsdmkPspZ1F1qRMpXd5DwL05PFWzrV45U+ZUibQJYyFEoUMrUBeTkBALRfhC" dynamics="1632.yx+U8aW+P1+)~",
        R"~(m8Gb+L2O18qd+82u.9qf+V3uG9Kh+s3OM9qi+.4OR9uj+Y4eW9al+s4Oc9qm+D5eg9qn+Q5ek9qo+g5Oo9mp+u5ur9eq+55Ov9Kr+F6Oy9+r+R6u09ms+b6u)~",
        R"~(39Wt+m6e596t+y6+89qu+96u.+iv+L7uD+Sw+W7+F++w+i7+I+ux+t7uL+Oy+z7OO+6y++7uQ+ez+L8+S+C0+T8+U+i0+Y8OX+a1+o8Oa++1+z8Od+22+.9+)~",
        R"~(f+a3+I9+h+C4+T9uk+u4+g9+n+m5+s9er+O6+09ut+u6+.+Ow+i7+L+uz+W8+Z++2+K9+j+O5+O++2++9+6++D.vA.n..L.vC.PA.W.fF.3A.j.vI.nB.t..)~",
        R"~(L.TC.1.fN.7C.BAvP.zD.QAPU.3E.iA.Z.jF.sAfc.vG.ABvf.fH.NBPj.bI.aBvn.fJ.qBPs.fK.9Bvy.PM.XC.2.DN.oC.8.vO.BDfBA3P.SDfEAHR.wDv)~",
        R"~(OAvT.XEPZAfW.8EPgALY.XFvnATa.QG.1A3e.hH.cBHp.LH.x....b6uH+ey+E8OU+q0+d8OX+O1+o8ea+K2+38+d++2+C9ug+m3+K9Oj+K4+S9ek+e4+Y9+)~",
        R"~(l+y4+d9+m+S5+k9+o+i5+p9Oq+25+u9Or+K6+z9+s+i6+39et+m6+69uu++6+.+ev+K7+C+Ow+W7+F+Ox+q7+L+ey+67+N++y+C8+Q+uz+O8+T+e0+a8+W+O)~",
        R"~(1+i8+Y+u1+u8+a+e2+28+d+u2+C9+g+u3+S9+j+u4+a9+m+O5+m9+o+u5+u9+r+u6++9+v+O7+G++x+u7+O++z+O8+W++1++8+m++6+O++2++9+O..D..B.f)~",
        R"~(..L..D.PA.X..G..B.n..K..C.z..N.vC.DA.R.vD.PA.U.vE.fA.X.PF.nA.a..G.3A.e.PH.DB.i..I.XB.n.PJ.rB.r.fK.7B.w.vL.PC.0.PN.vC.8.v)~",
        R"~(O.7C.AAfP.PD.FAvQ.jD.KAvS.DE.RAvT.TE.VAPV.rE.dAPX.PF.lAvY.jF.qAPa.7F.0A.d.vG.AB.g.bH.KBvk.fJ.yBvt.HL.HC.4.DQ.SC.x....Q9e)~",
        R"~(p+y5+z9+s+q6+.++v+S7+F++w+i7+J++x+67+O++y+C8+R+O0+W8+W++0+i8+X+u1+u8+a++1+y8+b+e2+68+d+u2++8+e+O3+C9+g+u3+O9+i+O4+W9+k+u)~",
        R"~(4+a9+m++4+i9+o+e5+q9+p+u5+u9+r+O6+29+s+e6+29+t++6++9+v+O7+C++w+e7+K++x++7+O++z+O8+W++0+u8+a++1++8+e++3+e9+m++5++9+u++7+O)~",
        R"~(++y++8+e++6++9+++++++........A.P..H..C.v..P..D..A.P..D.PA.T..F.fA.b..G.vA.f..H..B.j..I.fB.n..K..C.v..L.PC.z..N.fC.7..O.v)~",
        R"~(C..A.P..D.DA.R.fD.LA.S..E.PA.U.PE.XA.W.vE.bA.X..F.jA.Y.fF.rA.a..G.zA.d.fG.7A.e..H.DB.g.PH.HB.i..I.TB.k.fI.XB.l.vI.fB.o.P)~",
        R"~(J.rB.q..K.3B.u.vK.DC.y..M.TC.1..N.nC.6.fO.DD.EAvS.rE.nA.x....f8Oa+C2+08Od+u2+98Of+G3+B9Og+S3+F9ug+e3+I9eh+u3+L9ei++3+P9e)~",
        R"~(j+K4+S9+j+O4+T9ek+e4+X9Ol+q4+Z9Om+24+d9+m+C5+g9un+K5+i9Oo+W5+m9Op+q5+r9eq+65+t9+q++5+w9ur+S6+09us+e6+49+t+26+89+u+C7+B++)~",
        R"~(v+W7+F+Ox+m7+J++x+27+N+ez+O8+U++0+i8+Z+u1+y8+b+e2++8+g+u3+S9+k+u4+i9+q+O6+29+t+e7+O++0+u8+a++4+O++6++.....H..C.PA.b..I.v)~",
        R"~(B.v..N.vC..A.Q.vD.PA.V..F.jA.a.PG.7A.f.fH.LB.j.fI.fB.n.fJ.zB.t..L..C.x.fL.LC.0.fM.bC.2.PN.rC.7.PO.7C.DA.Q.bD.IAfR.vD.LAP)~",
        R"~(S.3D.OA.T.LE.TAfU.bE.XAPV.jE.aAvV.vE.cAfW.7E.gAfX.LF.kAfY.XF.mAPZ.jF.pAvZ.rF.rAPa..G.wAfb.LG.0Avc.nG.7Ave.HH.FBPi.3I.PD.)~",
        R"~(x...." dynamicsStart="0.0" dynamicsEnd="20.0" stereo="56.olOx....pvOx....0pOx....JyOx....rlOx....jvOx....IqOx....ByOx...)~",
        R"~(.pseX6u1.A.."/></References><Match mine="1024.4XdH5z8sinSRVVhNZG3I5jtdony0AthNF+LK53LaqnSxCmhNX7.J5jlSlnyYARhN9dpH5HQvfn)~",
        R"~(C2p6gNEGgG5LZbcnCGMygNPPBG5.lcany5CqgNOPsF5PYUcnS+U.hN+ltH57UzknyZMihNJ+EK5X3jvnCzjSiN1QUN5nH38nyez6iNA6RO53HW6nCi8kiNbV)~",
        R"~(sM53DCxnS4AzhNNP8I5v6whnShd3gNveUF5PnfTnCpuBgN+XRC5TYhInCK8ifNx0pB5DWbLnyBUAgNtXYE5.XZZnStLngNJEFF5TUkTnC+XzfN0yhA5fFsDn)~",
        R"~(SOhQfN6U1A5HB7KnSdF.gN9j7D5fWLRnSWryfNmSf.5vDKpmCkLncNZCBz4DeBRmiajccNvKb243TXcmyz9mcNKL4z4bWlGmyZCWaNCSJo4Pk9alSBblYN+h)~",
        R"~(3k4j2oPlCZPeXNVECf4LcPoki1HYUNaEHX4Xkawkipe2VNa8ic4XIM8kCrSKWN9SyZ4Xh.zkSsOaWNkBhV4TC3IkCS53TNaJXP4rbXsjC5t9RNMJRP4jDXIk)~",
        R"~(ic1KVNywiX4rnCekS5NpTNy.EO4.hLOkii.BTNhssO4PpwMkik8hTNm6YP4vzvujCw0qUNNr3V4jIJBkiHzLTNX6BN4HFcljyADKRNeWZK4zeOejisPDTNCE)~",
        R"~(sI4v4AUjypWoRNQ.YE4vtUujiHo5QNauR83.RcBjyJDaQNMbKA4rSbkiS8E7NNhO0x372fSiSet4JNVeos3PKIlhiEc7HNk6Je3PbrBhiYMvFNIa3U3jHjFg)~",
        R"~(iFUJCN8ZpJ3.u4RfSrXC.Newi92DBxieSLpO8MBejw23H63dyJSV7MN0Rt2vNajdiYH45McOso2jZcfdCzVJ5MFIcl2XmMXdi6lr4MsfNl2P+CddCm+d4MaA)~",
        R"~(1i2XORxcCCH83MU1gg2vB0BdCu1E4MmjZk2LUOGdSl9q3MIVPi2Xuw.dysGJ3Mn6De2fMVCdCKuS2MWM5c27j02cSS7T2MQroZ2LS9yciVbZ0MHEhY2bwnjc)~",
        R"~(y1PW0MsbnT2XjJRcy5qizMlIZP2vNywbyWghxMlU0K2fb7hbCjVXwMxnhE2bmNCbSqqjuMYuA81vPkYaClFIrMg1ht1j1LkZCZIIoMkm5g1P8UwYyAq6kM8j)~",
        R"~(DR13S5uXSyBogML5BB1bOG4WimgreMlyP20vV9.WStvhaMZ6up0jObkVCB9HZM1Y0j0XPEQVSI6eXMkQge0rP.DVy05hWM2qVc0TNgiUyPZxUMX.5R0.z+7T)~",
        R"~(yd7fRMuf0F0Hr.JTixqBOMc2wwzvQCkRSNHfGMEcWQzzmtOPSIvW7L2e6dybw4dLyfImpLeWhMxrKGuFC.8HQLnh4Xv." reference="1024.jTkf6z7ECt)~",
        R"~(CzeO3NP0Jg6XGfEtyYYY3NFlsg6XQDFticlT3NjUCg6PaOCtiM+H3N6lSf6LQK.tCEa42N5tae6Lna8sSKez2Np1Le6jdd7sy1iv2N6LGe6Plz9syIzB3Nyf)~",
        R"~(ff6PYYCtiiLS3NbScg63jcFtyJbb3NUZ7g6XLcHtC73e3NQbng6jvBEtSjDN3NQCkf6HqFBtSuxG3Ntlbf6TXNAtiJB+2NQROe6bD.5sS1NW2NPoQb6PFSrs)~",
        R"~(Sfxt1Nspha6XVtvsC54R2NsuZd6.IG9sS83x2Ncfcd676k0si1961NQcJZ6TFWksiEwJ1NiVqX67W8isCAFe1NJ5Ra63LtosiyZA1NmNmT6XtUCsSOLvyNej)~",
        R"~(4M6DDf1rSTjZyNvPnM6369urya1cxNMhiG6ziDVrys9tvNIi4.6jD6Bry03PvNUTv85nMrZqChpOrN.fMu5HBT7piBATqNdKWr5vR8xpSY5upNV6Gp5bQtqp)~",
        R"~(igfnpNIDRp53z7opCkR5oN20Qi5TsAFpCUkanNS6lg5H0wDpSnuOnNPP5f5rSR9oicpinNAsig5fxqEpCnO5mNAFZZ5bzgEpi2+UmNKFya5Hk1toiNykkNJa)~",
        R"~(LT5HQhNoyNyskNg+pU5D4eCoCokqiNwhqM53CKrnSQ1XhNsLQJ5n4AWnyZ67gNoVJD5zA+PnCwBLgNUbg.5zBkFnCVvheNNL1y4L2rRmyQC7cNfjvw47Tdtl)~",
        R"~(i8BdZNTdaj4L59MlyHyHWNFgGa4PFYZkitLRTN.K8J4DdDljy0lTQN3E2B4Liu.jSIrjMNWKhz37Fd5hSB3sINWlpk3rlkIhCCNWHNRSkb3nEGjgCQIiENzT)~",
        R"~(0Q37GL7fi.s.DNxDeO3vHyxfSra1BNccBK3rWBgfSaS0ANjciG3vG7bfyUT9AN0qLE3LAlIfShgYAN7sVC3DexIfiJcKANUtEF3fDfIfChQ1.NbFNC3n8hHf)~",
        R"~(Sq2b.N+JmA3jfYEfC1Kn+MTTJ.3f2N.fS7Bt+MzTf82TzlueicFs9Mw1272TmskeCE+C9M9lS12n1mUeS+kr7M7bJw2v912di6w.6MiSqr2TQFldCmkF5M55)~",
        R"~(vl2PB6LdiggP3MQs7d2j77fcihTqzMLPRQ2rG+ubS9RywMZusD2Do+CbibR0tMYd901nes+ZiQYspMMi5l17dcNZCmObnMDUJd1v2YeYiPrKkM0gGQ1TjV5X)~",
        R"~(i3AGiMvCNJ1HqRfXyBBtgMX0GE1DZbUXSfmyfMmkSB131GAXSuPBeMerx40HzKSWizFAbMueBr0fZkcVSRCgXM83ZX0TfE7TC1ZCQMsbh3zfn+hRyeg9EMbr)~",
        R"~(ADzH64wNyVnOzLEANyxXakFICxxZZL5lr.w." seconds="19.84" name="reference"/><Dynamics reference="reference" hash="1e11a3307f)~",
        R"~(a88fc0954fc284cc1d16aa3f2edde888cd0806c2cf43e04cc29729" regionStart="0.0" regionEnd="20.0" seconds="20.0" data="1208...P)~",
        R"~(F.HC.KA.Y.zG.VBvq.fL.gCf9.LQ.rDPQA3U.2E.jAjZ.BGv1APe.MHfIB7i.XIPbBnn.iJ.uBTs.tKvAC.x.4LfTCr1.DN.gCP3.DN.gCP3.DN.gCP3.DN.)~",
        R"~(gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gC32.XMvLCzv.nKfvBzo.3IPUBLi.OHf5APb.eFvdAnU.+D.IAXP.hCPu.bI.yAfT.PC.Y.v++O9+E++o+m3+r8e)~",
        R"~(T+Wy+X7O.+Cv+.7O.+Cv+.7O.+Cv+.7O.+Cv+.7O.+Cv+.7O.+Cv+.7O.+Cv+.7O.+Cv+.7O.+Cv+.7O..H..C.f..7++5++7+m9+b+ey+u6+..f..L..B.v)~",
        R"~(++q++x+O5+y8+M++t+i9.8dus2uM.ZCPTBfO......jA.x.vR.PF.8Afk.7J.HCP3.nO.SD.KATT.dEvcA.Y.oFfvArc.zGPCBXh.+H.VBDm.JJvnBvq.UKf)~",
        R"~(6Bbv.fLPNCH0.qM.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gC31.HMvHCzu.XKfrBzn.mIfPBvg.2GPzAvZ.FFPXArS.VD.)~",
        R"~(7.rL.kB.f.nE.0.vC.n9+D++m+m2+T8uK+mv+k6Ow9Wp+H5Oa9yl+r4Oa9yl+r4Oa9yl+r4Oa9yl+r4Oa9yl+r4Oa9yl+r4Oa9yl+r4Oa9yl+r4Oa9yl+r4O)~",
        R"~(a9C..O..G.XB.t..M.XC.0.PL.jB.b....7..b.fI.3B.z.fM.TC.w..J.vA.nOfl3GG9eBfm.nq.2C............A.o.fP.rE.zAPi.XJ.+B.1.DO.JDv)~",
        R"~(HAvS.UEfaAbX.fFPtAHc.qG.ABzg.1HvSBfl.AJflBLq.LKP4B3u.WL.LCjz.hMvdCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.6Mf)~",
        R"~(UC.y.KLP4B.r.ZJPcB7j.pH.AB7c.4F.kA3V.IEvHA3O.XCvr.zH.nAfP.zA.2+uz+y5+G9eX+yy+V7e79ur+l5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5O)~",
        R"~(f9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+..PC.bA.f.fI.jB.p.vI.DB.W.fB....M.vE..B.l.PJ.jB.m.PH.bA.J..5Crv8oae2+C9+XK.)~",
        R"~(.A.....PF.HC.KA.Y.zG.VBvq.fL.gCf9.LQ.rDPQA3U.2E.jAjZ.BGv1APe.MHfIB7i.XIPbBnn.iJ.uBTs.tKvAC.x.4LfTCr1.DN.gCP3.DN.gCP3.DN.)~",
        R"~(gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DN.gCP3.DNvdCX0.vLvBCTt..KflBTm.OIfJBPf.eGPtAPY.tEPRALR.9C.1.LK.MB.Z.HD.c.v8+K8+r9+g+G1+77u)~",
        R"~(E+Gu+K6uo9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5Of9Cn+.5O..LA.i.vK.fC.8.fO.jC.u.vG.f....v)~",
        R"~(D.LB.u..N.zC.9.PN.7B.e..B.Hj.2QOazC8+P+OsBHM...." stereo="114.a1+R9609olep461...fDArM.OsuJ7mB+xM...bq+i8uT6Wq90pebC...bG)~",
        R"~(vdA7z9Jyex7G2...vc86j+dsOq4yZ9tM...DS.UCvS6SB+jvubC...s4+c+K09Iqex5G2....7AHW.Psuv7KL+wM......"/></ProRefState>)~",
    };

    juce::String all;

    for (const auto* piece : pieces)
        all << piece;

    return all;
}

//==============================================================================
/** What the plug-in was given to play, from its first sample on: seven steady tones, louder and
    softer five times in two seconds, each with a part of its own on either side, so that the EQ,
    the four bands' dynamics and the side gains all have something to do.
*/
inline float inputAt (int channel, int sample)
{
    struct Part { double hz, level, side; };
    static constexpr Part parts[] =
    {
        { 62.0, 0.16, 0.20 }, { 187.0, 0.10, 0.35 }, { 523.0, 0.07, 0.45 }, { 1370.0, 0.05, 0.40 },
        { 3110.0, 0.035, 0.55 }, { 7230.0, 0.022, 0.60 }, { 11900.0, 0.012, 0.70 }
    };
    static constexpr double twoPi = 6.28318530717958647692;

    const auto seconds = static_cast<double> (sample) / 48000.0;
    const auto level = 0.55 + 0.45 * std::sin (twoPi * 2.5 * seconds);
    double sum = 0.0;

    for (const auto& part : parts)
    {
        const auto angle = twoPi * part.hz * seconds;
        sum += part.level * (std::sin (angle) + (channel == 0 ? part.side : -part.side) * std::sin (1.013 * angle + 1.0));
    }

    return static_cast<float> (level * sum);
}

/** What that build put out from it, restored into a new plug-in and played in blocks of 512:
    samples `firstFrame` to `firstFrame + numFrames`, as they came out (6142 samples late, as that
    build was in Mastering), left and right.
*/
static constexpr int firstFrame = 24000, numFrames = 512, latency = 6142;

inline std::array<std::vector<float>, 2> played()
{
    static const char* const pieces[] =
    {
        R"~(4096.4kcO8BqU9wq2DEKu1TyF8Z2Et0qpDubuHQwB9luP22Kqk8Yunaam85mR22KeDMguPaD+8RlzC26aTJYuGTe8796.etCqo5Guzd9g8hRsU1a0cqPupmA)~",
        R"~(l7ZZUE0KgG9YuHdlv85gRA3q7juguaCc+85gvJ1K0l7Wu8Ln28hHRG36hnTduX3ax8JknW2qiWibueaft8xEoG362fiju.DdS9ZuNW3Kq91dukLt.9lPAC36)~",
        R"~(KOIcuEmUu8xf.z1Kqa6QuJzw87.rWbzCiF8CurIPC818MAvaMso.OfpVg5ZDnCvSJAxNODZfA7nFiIza8X9HuNHET8zVJp1iGhpVOQC2F8Dl0xzCyjPNOTqc)~",
        R"~(k6hVE0riFYoPOpDMN7zs2u0qaZBaum9wT8hQDEyKDSBMu.b556RmmoyS5OULO7SN66pIL6vyUMpYOPRkw83H9r0iuTOPOSirL8LT8mzCr8aKO7kWM8nNrB2S)~",
        R"~(GIdbOZqkV8nRKE0STuebOn5O.9HN2d2CNW3bOJbW28nbmb1CeSHHO3qrK67GrVzCbq7POWAHk75qm.0arpbNu3i.m7B.o3yqKzm.uW4oH87vAnzC0gK4tp3Q)~",
        R"~(b7JToZyS367SOy6mu7fz77wC4cZQOuHnB8X0KVvCXyxOOduUx8jQWF3ymoWdO09L48HGUZ3CVF5hOzf.H9P0mk3iMwDjON3hL9biJw2SnBUbOBIR.9jyMN3y)~",
        R"~(CoedO3xE18rspE3SiLnfOZj848L5X+2CQV9hON68N9DpKV3C2BJfOum0E9P2Od3CPgifOA49B9vKwt3iGQgiO0SzH9n+vu3iL2llOT8Ch9XVLG5C0lsnO0MA)~",
        R"~(m9jpdf5i8RRoOJgyj9vrTf5CYQ8oO1Qqh9Xre+4iwBenOB2gh9Pih94yq5smOhIXh9X2qI5CqXMmOjbeY9r2m14iNgKmO9DGS9nqBx3i2rJiOJoaI9P.SC3C)~",
        R"~(7NBeOxahC9jvsW3SVfjfO7.HC9ntYr3iL75iOwatM93oQ53CXTEkOxoQU9nTq73yAy7hO6qBN9fsF03Ssp2gO9haE9.Egj3CMochOpWWE9vDgO3CCM2gO4N9)~",
        R"~(G9.YoK3yRBjeO8PV78nudJ2iOO3WOGvNG8fsKQzCwSfMOPpfV6vcwWvK.P.1tv7Qk5.P6EoCmykFOy9oH878vQ0ivcYSO3TQL8LAHi0SRPOXO1+0f8HsGI1S)~",
        R"~(LHVYOT5+i8D++C1ySTjYOnSSy8Xam02CFnCfOOPs.9r9mD3i5lHfO9ao+837bA3Cy10eOZLC08v29S1ChkATO9vsB8fFuqyiVenNO6+v57r7yqxCyX59N.JO)~",
        R"~(F6ndTWwS8yuNO7d1E8jSHQzCXXoLO3Yr76.IHRsKz8j5N5C8t73IUvySxneKOf3Gj7HtoyxyXAWPOrR1U8nc5i1iewCbO.uon8nV.a0iLWKSO3I3O8PoArzi)~",
        R"~(CYrMOhGAA7.DPpxqdUgWug8eq8VkIa1a.MOWujS2i8BNkI2KUl.euHye.9BWhM3KRh7funKe.9lIaE3KJx1huJcuU9ZcNX46kJCjuFrDM9Rjuu36gxOhuz8E)~",
        R"~(H9Nbls3KR8ehuzKg78BOlW1KpnzYuNlo08Jzmr2qwToduTHK98FLYz2K7eabu29Mv8RALK3q1dLiu3jcI9dNh.3K6V2duqMK.9BABC3KMDAgurtaM9BkhF4K)~",
        R"~(K3ShuPJiA9BBRf36+18julBGV951gF4qkVtiuRJUI9ZX7m2K+q6ZuM4C38te5C3qXdDaudjJt7B34ipasJe.uxl6X6lCYPtKGJPOuH9r.8ZoZwxC1e0XOHSq)~",
        R"~(Q8vrr.tCMnv4N3pAB8v3mqzCANOTOlnmk8nI4R1igrABOem5N8ZgKwyKi.sCOXY9A63nmWzK8cQUuSHSb8ZArs1qJItZuvzMt7hWiwyCjbf4NwQMN8tkefzK)~",
        R"~(XRlhNupEc7.uigxygKySOZqVS8.W67qKg9MRuUgFi6DdIW1C4TfZOcEwT87Eh9zCL0MUOe0f.8roFnyCExsYOLRg08jSU+ziuBWQutZaW8p9axyqE+UPuvus)~",
        R"~(R8VZQrzqZHhTuH0408hihQ3qgx2auMOJp7ZMnbxaBj7Wu1JCl85zTF1K6ZyYunwfj8BQKqwKBy4MOZI3R7RBPL1qRYATulvhu7b0d20CX5JYOPX4x8PQAj2S)~",
        R"~(ycQYOpZvP8P6ZN2yGrqhObT7F9n15x1Sob6VOeolc8nvtA0yg38SOS+6t8b3wz2iZRwXOneka6XxTSxSqaLZORYqy8bxpu1inkrZOn3xk8P0UUyCvyWJtfua)~",
        R"~(W8jXF92Ck2FeOfW4h8T9h.1SGFmbO.t298jcXY3CRfRkOBPrc9vUXH4CRsrfOm0qF93s6U4CjvHlOCKXP9faLq3i5YVgOFifx8LjdW1iHuUeOQcJL9vIPU3S)~",
        R"~(4sOYOv1DI8n.3J0CRP9SONDcF8HaQF0CJ.kQOym.E8R5ef2KED+buHF9M8B.NdyaMy2Tu237d85A4+0KR1+Yu7sPk8p5NDwKGKbSOb2Lt7TfZyzamvzXuS0U)~",
        R"~(R8ZGTUz6jfoPuh1Rn7FN8JyacPBZu3zJ.9ZY4M2qYw+QuzRev7RX3v0KbZ7au5W878JQyb3qBb0hu.LvD9Vv5.3ayAFiuxg0e9lVfM5Kq0.nu33qX99VFO4q)~",
        R"~(4QgiuKr8L9VdMS4Kypalu7OKO9V+fw2KFBYbuefK+8JtFY3qIEJhul6BI9VSIO36tUUau2ByS8R6mJ1qjbpcu3eP18lAgD1qxbcYuKGYt85L7B1qNhNIuUrH)~",
        R"~(g79z7K0qLRfWusRHP8Bl8O0qk6NXuGZuS8plNqya8rKSuCVGk8hh.o06lPg8t3wTp7bQFbxyeREMOm2HE8b1CtxCHtcataH.O7j.lNzSctkHOXGIA8RxPq0K)~",
        R"~(j02TujDsM8lyGpz6uN4IuftSR6.A+EvKdeyOuaJOh7pCYJyCYS+ROv7N77vLc7wCH7d9NlFLE7xts7wqucBFOBDjW8nUI90S78oSOSKwR8zZOo1Ce06dOxJR)~",
        R"~(D9zbMn3CAm0hOy4ED9HOgX2iGcIcO5.F+8H3DB3CToXcOr9Pn8PoP40Cmf2TO8Tha8vMe31CC.CeORLa28DqJV1SEutTOZSPR8XL4g0SNOSVOR2+O8fq4jxi)~",
        R"~(fHXJunVDN8BQ94yKZ6L.OUhjE8XAVtziA5MQOlrK97HJbVzCXkzWONVyu8X7GR2yx1tYOHZCB8.dqAtC.DRYNPdPf7vrKLzSS+QQOPvHc7fXZnvK2sdCuhbQ)~",
        R"~(f7HVHB0yOvYWO3FSN8.UzduCyjGQuSNaW8pknpzqj0GMutLmC8RkQC1qxlOauBOFt8904G1qRqnIu5DG.8HKIL0i25+OODFVT7H6MRyy0duVO5lXo8fklx1y)~",
        R"~(RL0YO.0JQ8Pj0sxiLI0POrq8s87aUN3io+bgOT9pB9HC2G3Scu.gO7W+G9Ph283irUekOjyEQ9T9tD3CVgeZOecgq87Pqg2iwNoeOBi4+8PDg92yUv5cOxOZ)~",
        R"~(u8fQCz2Ssm4iOA9fZ970lX4SBNIiOPNcH9Lk5d3iLI+gO.xPM9f2WR4iUacjOqTXE9H6FC3CkzIiO7ZBb9PxsE5C9+inOkxVh9rG754CqyTkOzfoU9.Nf+4y)~",
        R"~(j8KnOTeMR9PRXD3iKfncOhBx18zGzd2SLfYfO8BNJ9jyad3Sc6rbO7Bfl870js2iLiChOzWYE9X3dl2imAFaOPJxQ8..LmtCwH3DOId3j8rA8O2S1AYXO2tm)~",
        R"~(A8jMZn0CVzxbOECJ.9Lele3C8jFjOeDjK9DAqK2S0oHXOc19x8feUI3iRbPdOF2rk8ffS80C8JtTO9Cj.8Lnt30C8yofOiGhJ9P2Vu2CZygXOgjhl8LhYH2C)~",
        R"~(7EmaOxxNq8Txl51imTZWOHGiA7pqhPyqfS6RO6Lw38fZ+q2ilpMcO76c987fIN3iSPwfOUItJ9rfGs4ihvrmOYtPM9T3Ws2SWENfO1SqI9XJTp3CNt7hOHfK)~",
        R"~(R9nVvB4C.OWgOb4fE9XKbg4CjZznO.iZe9fZFF4iZ1+hO26AG9j2jo2iYHqcOBu.D9vQCK3ipmDXOrVhT7PCOC0C.3gcOZ1698LXaD3S9SngOuDyC9XWMy1C)~",
        R"~(68NYOX2e+8XeVe3yCVscORsLL8Puk0yyyXLQOz1467fGgO0iPI8cO72l.9fq7Y1izFmQOeTSk8XBht2ShBJcOF3zg8fltzzCn.luN6epi8hQnH2Ks.AVu0KL)~",
        R"~(w75RyB1qImRduPX7z8RsTY1KlcoXuoL+R8BiReva8poDuZaoo8RpiH3KBhKdubz4k8xcyu1664Odu.UV28Z2AZ2q0Qoeupwux8xdsSxaW6TRO7Vhq7vb.Axa)~",
        R"~(HjJ.uiacS73EHTtSy8P0tFaW.7riQ1vaj12YuNkK68p8We1q1NLLuji3g71xHgyKTjYHuv+fE798gHyamrTIuBf607HjBwziA03.uQopi89Rbf16Z3oWuH7x)~",
        R"~(a85gNJ0qDo+HuMqRW6hYg.yqWMfJuTeMI835MQ2CsB6cOZuNr8nKFb1y7ZHXO+WSC8L64IyCEAbTOlgcX8f+BfwCPtDMuIVyX7hlJwxC41IROXwOS8.FOE1C)~",
        R"~(6GUVO6iKU7rV6LxKI.78tnict5zxrFzq7aqZuSwK48xty+2qTJpfu4cn98JJym1K7nWVuO6Bi8laDn16XzCXuPkYB8ZmVVyKg2oPu6IAM8hm9M1qRd8cuCxr)~",
        R"~(.9lahd2KXP3ZuZcGr8hMqC2afbXauIWSk8BmUu06fV1Quj9Hh75aihxaplSVuBVXv85Fji2KK8+du2lMA9pZAT3qCe6guNKeJ9hXAv3qzr6gubqn68tGWm1K)~",
        R"~(+vsXu9BNh8hVJG1qL5UXueXnf8Vkdu064AZVu.cgh8Z3ys16bFbau7Zzk8lyB9zajN.Guj43f7vlzZzSzlmTOIi0d8f81h1SH8zaODfgs8TuDU1ybiAUOuNj)~",
        R"~(x7.xaFrCvh82tvwGg636jJvixAp7NNjqP7v+osyCObWSOLr4W8fWqI1ClFkYObATd8LvbGzyJtVHOq5NP7.TlOmC4vHHuN5xh7ZRvjtK7IJpNrf++67YPPzC)~",
        R"~(DNPYOG6Qs8jLIv1CX3kaOui1w8LAQl1ioC2TOgUxB8vFHYyC.+PiNRSEA85bqdzaOwTMubDU37BnmVzqsg+Ku.Tfc4h8XmtqZ0QOuf7wF8JLeZz6s3TXuT0N)~",
        R"~(28xnCA3KYENfuJs6F9R7R536uuGiuZipC9ZMJ.3qHlAfu64my8pW9D1qKLwWu6.nm8NneI1K7Q3Su28Lg8Zo7b2a6sZeuwZH285Oiq2KguXfuEZs38BuMU1K)~",
        R"~(.GAYus3lr8ZaBI1K1N4LuBeXu7RL8e06EZgXun1Hh8l9gN2KwYZgul4nE9Vkr02KC.TfukunI9RVDb3q7flcudBOq81jfm1q4hsTuj1gH7Rcs3xKT3IXuAeR)~",
        R"~(d8RBtXy6j5BPuIdli8t5ia1KXoFVu7c0c89gOU1qwtZPujL5+73EpizCDh86Nns5x6.)~",
    };

    juce::String all;

    for (const auto* piece : pieces)
        all << piece;

    std::array<std::vector<float>, 2> channels;
    juce::MemoryBlock block;

    if (! block.fromBase64Encoding (all) || block.getSize() != 2 * sizeof (float) * static_cast<size_t> (numFrames))
        return channels;

    const auto* values = static_cast<const float*> (block.getData());

    for (size_t c = 0; c < channels.size(); ++c)
        channels[c].assign (values + c * static_cast<size_t> (numFrames), values + (c + 1) * static_cast<size_t> (numFrames));

    return channels;
}

} // namespace m4session

#pragma once

// A session as the build before the stereo match saved it (its state code is that of the build
// with EQ and dynamics alone): a reference in the first slot with its region's dynamics kept, an
// EQ match and a dynamics match, the EQ on at 50 % and the dynamics at 100 %, Mastering, 48 kHz.
// Written once by that build's getStateInformation and never by hand; the tests that open it
// put a path of the machine they run on in the place of the slot's.

#include <juce_core/juce_core.h>

namespace m3session
{

/** The session's XML, as the plug-in wrote it. (In pieces: some compilers take no long literal.) */
inline juce::String text()
{
    static const char* const pieces[] =
    {
        R"~(<?xml version="1.0" encoding="UTF-8"?> <ProRefState stateVersion="2"><PARAM id="bypass" value="0.0"/><PARAM id="dynamics)~",
        R"~(Amount" value="100.0"/><PARAM id="dynamicsOn" value="1.0"/><PARAM id="latencyMode" value="0.0"/><PARAM id="levelMatch" v)~",
        R"~(alue="1.0"/><PARAM id="listenB" value="0.0"/><PARAM id="monitor" value="0.0"/><PARAM id="playMode" value="0.0"/><PARAM i)~",
        R"~(d="referenceTrim" value="0.0"/><PARAM id="toneAmount" value="50.0"/><PARAM id="toneHigh" value="20000.0"/><PARAM id="ton)~",
        R"~(eLow" value="20.0"/><PARAM id="toneOn" value="1.0"/><PARAM id="toneSmooth" value="2.0"/><References active="0"><Slot ind)~",
        R"~(ex="0" path="/tmp/ProRefTests-1ce99ba22178b676/reference.wav" name="reference" hash="73daebfe4c4ba385a7746d667b09feedaed)~",
        R"~(d51d6313525082200d5d8bc8c9f6c" duration="40.0" regionStart="0.0" regionEnd="40.0" profileSeconds="40.0" integrated="-22.)~",
        R"~(36842177649028" range="3.467931252145217" truePeak="-3.643256217739566" spectrum="1536.3xtyrSN64ytCsKR6309Vtqu6w8NzuGB7l)~",
        R"~(AOovCP7dHu4xG27cOuMzGH8QSeN0GY8aWeG1ek8AZOm1eq8Qau51Su8xaO716t8la+y1Wq8WZeb1ai8vWel0qR8ORujy+n7DG+Kvil6S2N+rqH61vN3qu45L)~",
        R"~(stBqKr5.p9Npqe53lddomS56iNunKH5HgtEnyB5Ri9Wpm55Tx9BsaS60zdFsSP69yN+rCO6Ty9srWJ6RxdgriH6BxdbrWE6sv9Cr++5zuN7qq95Xu9uqa55h)~",
        R"~(tNqq+35wsdXqS15Ts9Oqix5gr9Gqav57qd6pus5lqdypOq5MpNipWo5Cpdcpmk57nNJpWg5Pn9Dpqe5smN5oKc5.m9ooyX5xktboCU5qjtOoSQ51itzn+L5J)~",
        R"~(i9nniH5jgNXnuD5yfNHne.5Lfd4mq841dNumG64qddrma44rdthmW34.ddnmm34Vdtmmy34Xdtmmi34Md9im2349cNgmy242cdemS24qc9Ymi14dcdXmq04b)~",
        R"~(cdVmS04Uc9Uma04BcNSmyz4Cc9PmGy42bdNm+x44bdOmmy47bdOmaz4QctRm2z4ZcNUmS14hctamq143cNcmi240ctemy247cNem224.dddmm244cNbmy14r)~",
        R"~(cdame14ccNVm604RcNTmmz4.cdOmay42btLmmx4hbtGmqw4WbtiLqKyMx7WLK.yturxM2Yyh0LGMaLyWwbuKGtxdGcDRWjz0IcnRqrzwKsjbi02oAtDg+X3x)~",
        R"~(G9BpG+5Uydasad6CCORxGm7zGeuwSR7nAO+tmq5bltonSe4BU87TKF0UPsWTOJ0g6r0Ma4xKr78Ka8xdubsK6zx4prOJKexslbuIGZxnhrvGqfxjzbHYa.23)~",
        R"~(FNQjWr43f9NoqX5Amtwoqa50l9zoqZ5+kddoiW5aktZoOS55j9KoiQ5jjt9niR5+jNNoiQ5Aj9aniF5OftXn2G5Yg9Un2G5xgdZnyB5WgNJneA5vft1m2844)~",
        R"~(d96m6846dtymK24ectYmev4zb9OmGw4nbtHmSw4dat6lWs43YNmlKo4lYtflmk4YX9ykWe4hW9zk2c4CVdvkyX4BVdYkKU4UTtCkuS4NTNxj+M4MStujKN4w)~",
        R"~(RNojqJ4kR9ljmJ4ZR9ZjqF4MRtejSI4fQNijKH4+QtZjeG4KR9oj2E4DRdkjOI4GRdajqG4kQtZj6E4WQdMjuF40PtWjWD4MQtLjyE4jPNLjOD41PNIjKD4+)~",
        R"~(PtOj6C4sPNUjKD4OQdVjaC4NQ9QjSE43QtejGG4fQNbjCI4DR9bjaI4JR9fj2H4+QtbjOH45QtcjWH4vQ9kj2G4kQtUjaE4TQNOjmD4CQNQjSC4KQdWj6B4y)~",
        R"~(PNQj2B4oPdGjK16t8deuG46j99sue.7zBeZw2c73Hecxer7KL+VyeH8.Uey02i8XZu416x85cuu2q+8vfuZ32F9Zg+w3KN9Siu13eL9CiuD4SR9Hje332L9L)~",
        R"~(iOX32D9yfu226z8vY+b0eI8eKe7v6D7t894tWl682dwsaX6M09CsSM6UxNVrqA6butmqG15hrt+pat5ZqN5pew5CxdTs2g674NwtSq6z5dgtWl6t49ctym6B)~",
        R"~(4NTtWi6F3t9saf6.39ysGb6x0NcsiX6U19dsqV6U0NPsaQ6bzNKsmN6Ky9AsaK6qx9yruI6Xx9erqG6xv9Xr2F63wtLr+.6BvdDrq.6HvNzqa45NtNjqO55r)~",
        R"~(t9bqi25hr9PqG051qNCq6t58qNup6n5Xp9npGm58ntTpKg5xmtyoyb5BmNooGY5fltaoaY5KktOoyP5oj99nGQ5Sjt7nOQ5yiN6nSM5ziN2n+O5Xjd6n2O50)~",
        R"~(iNxnSP5oi95nyM5Wi9vnOM5li9yn2K5yhdznaK5ohNsnaL58htmnaJ5Ai9xnmH5jhdtniH5bhdinmI5ShdfnSJ5Xh9in6G5ehtgnuJ5ThtmnqK5MhNvnWJ5G)~",
        R"~(idqnaM5+h9wn6L5AiNynSM5Gi9unGM59hNwnuL5uh9snqJ5Ei9vn+J5ghdtneK5hhNkn2I52gNdn6G5.h9bnKG5ogtZn+E5" overview="2000.MqD2hDtG)~",
        R"~(g+Q3eLdGi2Q3cLtGhCB3cHtG0yf7LD+CvCw6Q.eDtGQ6Qz9DtOA6Sz9DsaQ6TzdEqSQ5UvdEqWA6UrdEqOg9Fn+A4e.9Gf+A4iP9GfOB3i.9HbOB2i.9HbeB)~",
        R"~(3i.9HbOB2mv8IfOB3m.9HbeBlmf5ZrdEqaw5UrNEqOA6TrNErOA6Tj+A4e.9HfOB3i.9HbeB2iv8GfOB3eP9HfOB3i.9If+A3ev8IbOB3i.9IfOB3i.9HbOB)~",
        R"~(3iv8HfeB3i.9HfOB3i.9IbOB2qv8IXeB2qv8IbuB2mv8IbeB2qv8IXuB2mv8IbeB1mf8IbeB2mv8IbuB2mv8IbeB2mv8I7bOXOh2cP9Fkyw3cHNGh2w3cT9F)~",
        R"~(kyw3cHNGjyA4cPNGkyA4ZPNGi2w3eLtGh6Q4dreA5aP9GfOB2iv8IbuB1mf8JT+B0uP8KT+BzuP8LT+BzuP8LPOCy2v7LPeCzyv7MPOCyyv7LPsOcSB4dL9F)~",
        R"~(juA4cTtFiuQ4dPtGkmg4cT9Flug4bPNGiyg4YTtFlyQ4cf+F2m.8JPOCz2v7MHeCx+P7NDODvGQ7Q.ODu+.7Q.ODvCA7P.ODuCw6QnMNE+R3iDdGk2w3aLtG)~",
        R"~(kqA4aH9FiKB4bTtFkqA4bT9FjuQ4bHNGkyQ4aTNGjug4dPNGiuQ4bTdGiyg4ab+G5aP9HfOB2if8JXuB1uP8KT+B0u.8KPOCz2.8LPeCzyv7MLOCy6f7MLeC)~",
        R"~(f2.5dj9EpWQ5WvdEoiA5UnNFqew5TndEpaQ5VntEqaw5VrdFqWg5Vr9Epaw4VrNEoaQ5UTtElmA5WftFoeg4Xf9EnmQ5WjdFoeg5Xv9E5aP9Gj+A2ev8HbOB)~",
        R"~(2iv8IbuBy6P7NLODw2f7QHuCx+f7ODuCx+P7OXtDoeQ5SvNEqOA6Ur9DqOA5VjNErSw5TvNEqWA6TnNEqSg5UvdEqSw5SrNEqOw5SvdErWw5TvdErSg5Tz9D)~",
        R"~(qWw5TrdErOA6TvdEqOw5TrdEqSw5VrdErSA6UzNEtOQ7O.+CvCA7O7dDvCA7Q3dDvCw6Q7NDtKg6R7NDtKw6R.uCx+f7NHeCx6P7NDeCw+.7NH+Cx6P7ODuC)~",
        R"~(xCQ7NDuCv+.v9bcLeCx3cPdGi6g3cP9Gh+w3bL9Gh+g3fLdGh+w3b.dGhyw3dHdGh+w3dz+.7Sv9DreA6af9FnuA4aP9Gj+A4eP9Gj+A4e.9GfOB3e.9G.OD)~",
        R"~(uKA7PDeDwCw6P7tDuKA7P.uDvGw6Q7dDuGA7P.eDuCA7R.uDvGA7Q7NDvKg6P3NDuCA7Q.ODvCg6Qz8Kg+Q4bPtFmmw4YX9Flmw4aXNGmuw4YfdFnyw4YTdF)~",
        R"~(lqg4YPNFtGQ6Rv9DrOQ6TrNEqSw5VntEpew5VndEqew5XrdEpeg5VnNEqag5UrtErWg5WrdEqaA5YjtEnig5XndFqeQ5Wj9EqWg6R39DsKQ6RzNEsWw5Tv9D)~",
        R"~(JSR2pDNHiGh3bLNGh2A3bHdG7q.+DreA6Wf9FnuA5aP9Gj+A4eP9Hf+A3i.9HfOB3m.9IfeB2mv8HbeB2mv8HbeB2mv8IbeB2mv8IbeB2iv8JbeB2mv8IbeB)~",
        R"~(yyA5Yf9ErSw5UrdErWA6VvdEpWA6SvdErSA6SndEqWg5TndEqWA6UrdErSA6TzNEraw5V39CxCQ7PDeDvGA7Q.uDuSg6R39DtGg6S3tDtKg6RvtDuKQ6R3tD)~",
        R"~(uGg6Q3dDtKw6Q3NEuGQ7MLeCx2v7OLuCw6v7MHeCx+P7NLeCx6P7NHuCx2f3OP9FpWg5UrtErSQ5TvdEqSg5SrNEqaw5VrNEzSw7MHeCw+P7ODODwCQ7P7dD)~",
        R"~(vCA7P.ODvGw6P7NDuCw6Q7NDuGw6Q.eDtCw6P3NDBGE1k38HeCh3e.9GfCh3f7MHg+w2f.9Gi6Q3fDtGf6g3e78GdGh3eDNHe6Q3eHdHe+g3e.NHgGh3e.tH)~",
        R"~(vWv9Ej+A3ev8HbuB1mf8JXuB0u.8JT+B0yP8KP+B0y.8MLOCzyP8LPOCyy.8LPOCx2.7ODODw+.7P.eDw+.7PD+CwCQ7O.ODwCw2kXdGniQ5XfdFneQ5VntF)~",
        R"~(oaQ5WjtEoeQ5WfNFoiA5Wf9EpaQ5VrtEoaQ5WntEoeQ5TrtEpWA6UvtErSg5VvdEpaw5UntEpWQ5WvtEoWg5VnNEqaQ5VjtEoeQ5WntEpag5Vr9Eqaw5WntE)~",
        R"~(piA5WrtEpaQ5UvdE2mf8IXuB1uP8KP+B0u.8LPeCyyP7O7tDuCg6Q3dDuGw6P79DuKw6R7dDuKw6R7dDuKg6Q7NDuGA7Q7dDuKA7Q7dDsKA7QzdDuGg6R7tD)~",
        R"~(uCw6RPdFpeA6VntEqWg5VrdEqeA6TrdErSw5VrtEqSQ5WrtEqSw5UrNErWg5TrtErWw5VvtEoag5VrdEqSg8UT+B0u.8KPOCy2v7MLuCy2f7NL+Cw+f7ODuC)~",
        R"~(aih3bXdFkmA5Wb9EnmA5ZTtFnmw4YbtFmig4abdFoig4YXtFnmg4aXdFnqg4YbdFmqQ5YTNFnmA5Yv9Bzyf7LHODx+f7ODODvCw6QL7HVCC3iL9Gi+A4d.tG)~",
        R"~(h6w3bL9Fh+A4bHtHg+g3dPtGi6g3dPdGf+g3eLtGhuw3ePtGi2g3cPNHiuw3bP9FoqQ4aT9Fkqg4bP9FiuA5YLeCw+.7P3NDtKA6QzNEsOw5Tr9DrOw5TndE)~",
        R"~(sSA6TrdEqWA6TndEpaA" dynamics="1632.jl+n5yx9Etuw6O+9dvON7aE+mwue7SI+jx+s7GL+Jyu07+M+lye57yN+ty+77eO+5ye.8uP+RzuI8eS+9z+Q)~",
        R"~(8SU+g0OZ82V+J1en8qa+S2u38ee+C3eE9yg+f3uJ9Oi+C4OR96k+y4ef9un+S5Om9ip+u5ur9Sq+45uu9Or+F6O09et+r6u79eu+E7OE+Kx+p7uM+qy+87eP)~",
        R"~(+Sz+G8+R+2z+Q8OU+e0+Z8OW+60+e8uX+i1+28ue+S3+M9uj+e4+c9up+C7+N+e2+W9+s+e7+W++3+u9+y++8+O..L..D.PA.f..I.vB.3..O.fD.PA.U.vE)~",
        R"~(.jA.b.PG.7A.h..I.fB.q..K.zB.y.vM.nC.7.fO.DD.BA.Q.TD.GA.R.rD.LAvS.DE.UAvY.TG.7APf.rH.dBvq.HK.1Bft.3K..Cvx..M.VCP1.DN.lC.5)~",
        R"~(.zN.xCf8.jO.9C.BAzP.TDfHAbR.sD.MAnS.AE.QAbT.LEfTATU.WE.WAzU.oEfdAvW..F.gAfX.MFfnAfb.GI.sBD8.AL.jA...NnOD6q493uuF7GE+8wek)~",
        R"~(7WJ+3x+w76L+Zy+576O+KzeD8aQ+hzOK8aS+C0uR8eU+c0OZ8OW+C1uh8OY+f1ep8Wa+91Oy8Kd+12+.9eg+g3OL9Cj+F4OU9uk+g4uZ9Wm+84Oh9qo+g5Oq)~",
        R"~(92q+A6ez9es+e6O59ut+u6+896u+D7eC+Cw+U7eF+Cx+k7uJ+6x+y7uM+uy+A8eR++z+U8eV+W1+p8Ob+S2+48+d++2+D9eh++3+V9el+24+j9up+25+u9er)~",
        R"~(+W6+59eu+K7+E+ux++7+Q++0+28+f+O4+e9+q+e6+C++z++8+q++9+eA.j..J.fC.7..S.vE.vA.d.PH.TB.n..K.7B.w.PM.fC.5.vO.DD.EAPR.3D.RAPU)~",
        R"~(.zE.gAvY.3F.zAvd.zG.EBPh.7H.TBPm..J.jBfo.vJ.zBvt.DL.JC.z.fM.dCP3.bN.tCP9.3O.EDvBAzP.QDPEArQ.gDvIAjR.vD.NA3S.DE.RA3T.TEPV)~",
        R"~(A7U.kEfZALW.9E.gA7X.ZF.qATb.WGfeBjz.fK.jA...pnOz6CC+ExOm7+K+Hy+z7iM+hye47iN+sy+77yO+CzeC8WQ+ZzOH8WR+vz+N8GT+L0uU8yU+i0+Z)~",
        R"~(8eW+B1ui86Z+32eD92h+y3uQ9mj+P4OU9qk+g4+Y9yl+74+h9Oo+e5+o9+p+65Ox9as+k6O69Cu+46++9mv+S7uE+Gx+m7OM+my+A8eQ+iz+L8OT+O0+U8uU)~",
        R"~(+u0+c8uW+O1+l8+Z+61+w8uc+m2+78ue+O3+G9uh+23+Q9el+24+l9es+67+Y+u3+i9+r++6+O++1+O9+y++++u..L..E.fA.b..I.fB.v..N..D.DA.R..E)~",
        R"~(.TA.W..F.jA.a.PG.DB.n.vJ.zB.v.fL.TC.2.PN.rC.+.fP.XD.IAfR.vD.OAfT.TE.XAPW.LF.oA.b.PG.8A.g.XH.LBfj.bI.iBPp.7J.2B.u.LL.ICf0)~",
        R"~(.bN.sCv8.PP.KDPCALQ.WDfFAzQ.fD.IAfR.sDvKALS.0DvNA3S.AE.QAbT.LEvSA.U.REPUAjU.cEfXAbV.tEfcADX.VFf5Arr.mJ.jA...AqOW7GI+rxex)~",
        R"~(76L+Ty+07yM+eyO47yN+2y+97KP+FzuB8CQ+fzuK8OS+0zON8CT+J0OU8iU+a0uW8yV+G1Oz8Gg+u3+O9aj+J4+S9Kk+V4eV9uk+g4OZ9Gm+74uh9Oo+d5+q)~",
        R"~(9aq+75ev9yr+i6+79qu+86O.+Wv+S7OG+ax+37OR+2z+N8OT+W0+W8uV+y0+d8uX+S1+n8uZ+61+w8ec+i2+48Oe++2+E9uh+23+R9+j+a4+X9+l++4+l9Oy)~",
        R"~(+m9+0+u9+u++8++++C..A.v..P..E.fA.b..H.PB.r..K.PC.3..O..D.DA.R.vD.TA.W..F.nA.a.fG.DB.j.fI.jB.t.vL.bC.4.vN.zC.9..P.DD.CAvQ)~",
        R"~(.nD.LAPT.jE.aAvW.TF.pAPb.TG.3A.e.DH.LBPm..J.jBfo.jJ.uBft..L.FCPy.HO.5C..ALP.GDvDAnQ.bD.HAHR.lD.JAnR.rDvKAPS.1DfNA.T.BEPQ)~",
        R"~(AXT.GE.RArT.MEvSADU.UE.XAnV.wE.cAXW.4EPnAzk.DJ.jA..." dynamicsStart="0.0" dynamicsEnd="40.0"/></References><Match mine=")~",
        R"~(1024.zioN2TyvFcS+BM0MepAX2rHSscCMaq2MIn0o2n.clfSrkAHNj6rq3rkediSf9dPNJnNH4Lnw5jCIFlVNYYr44jhl3nSt29mNXRFo5Th6IqCk+AuNNoW)~",
        R"~(D6LKW7ryHml1N4eAi679+iti7Ox6N2S+z6DYCpuSsfA.Oro.C7Xb.XvCub5AOBbMH7HOHivy85UBOuIGI7vasYvSnY3.Oouh.7nf1nuy2da7Np.8n6PIJ.ti)~",
        R"~(OzIzNf1rA6TCaSpCls0gN+jkv475QOjSX3QBNmNP12bBvbcS7NywMDOO.2D0oSaSpPbqMr50l17CDHZSr7vlMb0CT1rIY2XyeyJhM+1HD1H8GAXyMEadMOD5)~",
        R"~(y03ol5VymWkZMdpkl0DxOPVi8QabMpMlT1b2DnbyhsB7MOc0J3b.frgCrcgHNv1Ei3jh7Chil6aGNK6ob3r2H4gSrtxGNTYZb3DIqigS+8+ENNi.W3rzsUgS)~",
        R"~(TaoEN+zNW3XQJUgCOHPDNl7QL3n.Phfih5iANrx7F3D5mffSEI1ANqFvF3febTfC1je.N5oEA3zAmJfix6D.N8MG82HWzleCkPR9MLJA32LOygeCfnl8Mssy)~",
        R"~(02vorYeSNGg7MXbHv2v1rwdSizH6M9Mnu2nWR1dibqo5M2KHl2.AthdytcV5M5Ovm2DZzXdCkCF4Mzx9g2PmtCdSEM.3MY+.e2jD4EdSAkC3MBz6d2vnltcy)~",
        R"~(rzk1MGdNX2.PvNcCgOnzMvAUP2r2PNcyZEDzMeQWM27LJFcyK0YyMbNGK23vHgbyYaRxMq5rH2.jQcbSDJbwMxjID2b6OMbS6t5vMGmdA2.ZlDbyzO9uMWoc)~",
        R"~(B2b.PyaCpW6tMJSbz1DW+daC53XsM7l7x1zc8RayOj5qMp8Dx1HjhyZizgtpMRd+o1ncmwZicDSpMy5.o1H3wmZyhlkoMbnfk1DyWWZC0MtnMhfwh1..xEZC)~",
        R"~(m8WnM7Mqc1.ExyYS0FclMSkFW1PLSgYiIYekMjpDT1PLjHYS51fjMoC2O1zYS4Xy4NMiM5nIL1zSJsXyW6WhMfaKI1L3flXikFEhMi7FE1HWAVXSHqLgMOo3)~",
        R"~(B1nfjIXCQ68eMOH69032RzWyg3XdMjKx50P80gWiSVecMv0hz0vTmOWi71ebMZQXw0LVc8VCYvWaMXxhs0zHCpViMl1ZMj6Eo07tfjVCvCtYM3iPm0LknTVy)~",
        R"~(jnEYMDbdi0TzpJVCgLWXMUw3f0bbd9UibzmWMLyuc0jIOuUyxddVM4m0Y0bs2bUCI7kUMf6OU0jBqVUC9NKUMST5R0nOdEUCoPpTMmdQQ0v9ACUiy70SMtdQ)~",
        R"~(N0r96yTiYYKSMI9wL0n7cwTSdE2RMioBJ0nTVmTimQbRMz6lI0." reference="1024.fbjP2recLcyZra0MlwZX2L+srciIQf2MaH1k2fR39eCnceCNRcc)~",
        R"~(b3jDsVhSQNUKNe8K03DXC0iicTdQNZdjj4jM1mmSzg+gN2vPS5rAc6oCGQVoNj05r57MMjqy2qtvNIDeI63s6.sSbpx0NYerb6TBYAtycbl3NR5fj639sZtC)~",
        R"~(2734NfqXm6D.0btSGXv4NC.Wl6XxWQtC.Di3Nzh8e6.R+osCstwzNhLdK6zIfNrCM6wsN0yhl5zzgrnyaH3aNFeia4.Ph6hSqoM.NNeqt2TkficyF65xMZFC)~",
        R"~(D27vfray8wmrMtWEp1.hgPZSjTRmMDIgT17XiyXSg+ogM28LA1DYdkWSKcWbMsE9p0bYpTVizWHXMZZ2X0HFrJUCHRUUMyEEm0v8ECYShv.sMUgtL2H8eqcy)~",
        R"~(M0G3MK6Yf2nHPycCPwd1MvKHY2jocicyqZz0M.hyS27T6AciG1myMBlfL2zgqrbyYu2xM202J238IkbiV8pwMGsPC2rKsCbinU2uMTd281PSJ0aCy4GuMZjD)~",
        R"~(51HuHaaya26rMuvPy1PE3Qai1GPrMoTys1P5ZvZiChGqM0Kxp13vGiZyhmqoMIBEl1jkrWZCUt7nM.p+h1TpKGZi.hFnMoQPg1f+G6YivNwlMJ0HV1j0FXYi)~",
        R"~(anykMgO+T1zyEMYSh3.jM1v8L1zfmqXSbNQhMZEnH1PIniXifSogMd5eE1nRBTXiRSyfMsNxA1jtV+WCvT9dMvec30P7.hWiO.DcMcj4u0jeMHWC8HWaMPCZ)~",
        R"~(p0ThObVi76rYMoiUl0XyPLViYFOXMXwkb0v4EvUy8rTVMK3HV0raLOUS0aOTMn2fQ0z+8zTyQBBSMZJpH0bW4jTC9PCRMP4mG0TeffTyDkaQMFNpG0.e0RTy)~",
        R"~(HfDQMij5C0n15ZTiKiIQM2hrE0LuoYTC.ZNQM3R3E03H4YTSEeHQM+F7D0jocTTiOyNQM.DtC0LD6PTSdO4PMJpGC0bYZNTCW5tPM9sKB0XKUGTSGHePMM9I)~",
        R"~(A0P6oETClSMPMo39.0DuRCTi7IGPMnAg.0X7sBTyBLIPMoiO9znNk9SCoP5OMjNW9z7.V4Sy3r8NMvNl7zb1tySigA3NMCo87zXfx0Sy67NOMJ0V8z7v50Sy)~",
        R"~(aLrOMAKK.0DDM8SiAi7OMmU1.039hATi7aZPM6mbA0bCzITyQygPM53LC0HAqKTCp4xPMI39B0ruxNTyck3PMNtiC0DXJNTyhg5PMw+2C0PnQMTyjZzPMSZQ)~",
        R"~(C078PJTS1sjPM15QB0HrUITCgmcPMQQHA0ba6BTCINRPMcFR.0HUc.TC3txOMpG48zbrx0SyFGIOM3kl7z.cruSiWfqNMCpu4z3UCkSifeLNM5RU3z." sec)~",
        R"~(onds="39.85066666666667" name="reference"/><Dynamics reference="reference" hash="73daebfe4c4ba385a7746d667b09feedaedd51d)~",
        R"~(6313525082200d5d8bc8c9f6c" regionStart="0.0" regionEnd="40.0" seconds="40.0" data="1208.................................)~",
        R"~(........................................R.vJ.PD.cAfc.7H.nBPv.nM.yC.CATR.9DvUA.W.IFfnAra.TGP6AXf.eH.NBDk.pIvfBvo.0JvxBns.)~",
        R"~(cKP1BDs.JKfwBHr.7JfrBDp.JJPaBzj.rHPBBfd.HGPpAnX.qE.SArR.JD.5.bL.mBvg.XF.DAvG.n++T++q+23+t8OU+2y+o7eF+2v+M7eC+2v+M7eC+2v+)~",
        R"~(M7eC+2v+M7eC+2v+M7eC+2v+M7eC+2v+M7eC+2v+M7eC+2v+M7O.....9+u9+S++r+e3+W8+F+Os+C5+.....3++5+O8+y9+g+e0+a7+z9On+i9.gneF5+M.)~",
        R"~(eC.lA3A.........................................................................X.PL.nD.iA.e.TI.tBvw..N.4CfDArR.DEPWAXW.)~",
        R"~(OF.pADb.ZGv7Avf.kHfOBbk.vIvgBro.rJfsBrq.7JvtBjq.1JfrBvp.jJ.lBfn.0IPWBDj.hH..Bzc.5FvkAXW.VE.NAnQ.7Cf2.3K.dB.e.rE.3.PE.D++)~",
        R"~(L++o+G3+d8uO+Ox+L7+992t+s6e692t+s6e692t+s6e692t+s6e692t+s6e692t+s6e692t+s6e692t+s6e692t+s6e69C..F.vB.z..N..C.b..A.v8+u9+)~",
        R"~(b+O..X..K.PC.z..K.vA....1+u5+u8+nOPszCI8E.PC.Db.d.......................................................................)~",
        R"~(B.vF.PC.MAfY.7G.XBPr.nL.iC.+.TQ.tDvQA.V.4EfjArZ.DGP2AXe.OH.JBDj.ZIvbBXn.WJvoBLq.4JvtBrq.5JftBnq.4J.sBjp.YJvfBfl.IIPJBjf.)~",
        R"~(oG.xAXZ.EFvXAHT.gDf.ALN.ECvo.jH.nAfQ.LB.A.P3+G7+e9ee+q0+37uF+Gv+s6+29+s+e6+29+s+e6+29+s+e6+29+s+e6+29+s+e6+29+s+e6+29+s+)~",
        R"~(e6+29+s+e6+29+s+..PA.b..H.vA.L..8+O8+m9+b+Oy+C..E.vA.f..F.v..z++z+e5+y8+K+O5C3E81P+s+u6+JGvH............................)~",
        R"~(..........................................fC.bB..APV.HG.KB.o.zK.VCv6.fP.gDfNALU.rEPgA3Y.2F.zAjd.BHvFBPi.MIfYB7m.RJvnB.q.)~",
        R"~(5JfuB.r.AKPvBHr.BKPvBzq.zJPoB7n.yIvTBHi.RHv7APc.yFfjA7V.ME.KAvP.qCvx.nJ.JBvZ.zD.w.PE.f++Y+es+C4+q8uQ+Wx+G7u692s+c6e292s+)~",
        R"~(c6e292s+c6e292s+c6e292s+c6e292s+c6e292s+c6e292s+c6e292s+c6O..L..E..A.H..8+u8+y9+f+ez+C7+..v..T..D.f..z++1+O6+C9+Q+Ov+i9.)~",
        R"~(OUuP0iL.FCvyADB...."/></ProRefState>)~",
    };

    juce::String all;

    for (const auto* piece : pieces)
        all << piece;

    return all;
}

} // namespace m3session

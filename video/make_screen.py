import cv2, numpy as np
img=cv2.imread(r"C:\Windows\Web\Wallpaper\Theme1\img13.jpg"); img=cv2.resize(img,(640,480))
src=cv2.imread(r"C:\Windows\Web\Wallpaper\Theme1\img3.jpg",cv2.IMREAD_GRAYSCALE)
vw=cv2.VideoWriter("screen.mp4",cv2.VideoWriter_fourcc(*"mp4v"),30,(640,480))
for i in range(90):
    f=img.copy()
    # "fenetre" qui se deplace + texte qui defile => contenu ecran realiste
    x=40+int(120*np.sin(i*0.06)); y=60+int(60*np.cos(i*0.09))
    cv2.rectangle(f,(x,y),(x+330,y+230),(250,250,250),-1)
    cv2.rectangle(f,(x,y),(x+330,y+230),(90,90,90),2)
    cv2.rectangle(f,(x,y),(x+330,y+28),(60,120,200),-1)
    cv2.putText(f,"xeno_vid.py - editeur",(x+10,y+20),cv2.FONT_HERSHEY_SIMPLEX,0.5,(255,255,255),1)
    for k in range(8):
        cv2.putText(f,f"ligne {k}: valeur = {k*37%101}",(x+14,y+60+22*k),
                    cv2.FONT_HERSHEY_SIMPLEX,0.45,(40,40,40),1)
    cv2.circle(f,(560,120+int(80*np.sin(i*0.1))),26,(60,180,240),-1)
    vw.write(f)
vw.release()
print("screen.mp4 ?crit")

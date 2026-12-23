package vn.andy.smarthome;

import java.text.Normalizer;
import java.util.Locale;

final class VoiceCommands {
    enum Cmd {
        FAN1_ON("Bật quạt 1", "[data-dev='fan1'][data-state='on']"),
        FAN1_OFF("Tắt quạt 1", "[data-dev='fan1'][data-state='off']"),
        FAN2_ON("Bật quạt 2", "[data-dev='fan2'][data-state='on']"),
        FAN2_OFF("Tắt quạt 2", "[data-dev='fan2'][data-state='off']"),
        PUMP_ON("Bật máy bơm mô hình", "[data-dev='pump'][data-state='on']"),
        PUMP_OFF("Tắt máy bơm", "[data-dev='pump'][data-state='off']"),
        DOOR_OPEN("Mở cửa mô hình", "#dooropen"),
        DOOR_CLOSE("Đóng cửa mô hình", "#doorclose"),
        ALL_OFF("Tắt tất cả tải (2 quạt và bơm)", "#off"),
        BEEP("Thử còi 2 giây", "#beeptest");

        final String label, selector;
        Cmd(String label,String selector){this.label=label;this.selector=selector;}
    }

    static Cmd parse(String input) {
        if(input==null||input.length()>160)return null;
        String s=Normalizer.normalize(input.toLowerCase(Locale.ROOT),Normalizer.Form.NFD)
            .replaceAll("\\p{M}+","").replace('đ','d').trim()
            .replaceAll("\\s+"," ").replaceAll("[.!?,;:]+$","").trim();
        // Strip a small number of polite wrappers; never match substrings or ignore negation.
        s=s.replaceFirst("^(?:(?:hi|hey) andy|andy)[ ,:]+","")
            .replaceFirst("^(?:hay|lam on) ","");
        for(int i=0;i<2;i++)s=s.replaceFirst(" (?:di|nhe|a|giup (?:toi|minh|tao|em)|cho (?:toi|minh|tao|em))$","");
        if(s.matches("(?:bat|mo) quat (?:(?:so|thu) )?(?:1|mot|nhat)"))return Cmd.FAN1_ON;
        if(s.matches("tat quat (?:(?:so|thu) )?(?:1|mot|nhat)"))return Cmd.FAN1_OFF;
        if(s.matches("(?:bat|mo) quat (?:(?:so|thu) )?(?:2|hai)"))return Cmd.FAN2_ON;
        if(s.matches("tat quat (?:(?:so|thu) )?(?:2|hai)"))return Cmd.FAN2_OFF;
        if(s.matches("(?:bat|mo|chay) (?:may )?bom(?: nuoc)?"))return Cmd.PUMP_ON;
        if(s.matches("(?:tat|dung) (?:may )?bom(?: nuoc)?"))return Cmd.PUMP_OFF;
        if(s.matches("mo cua(?: mo hinh)?"))return Cmd.DOOR_OPEN;
        if(s.matches("dong cua(?: mo hinh)?"))return Cmd.DOOR_CLOSE;
        if(s.matches("tat (?:tat ca|het)(?: (?:tai|thiet bi))?"))return Cmd.ALL_OFF;
        if(s.matches("(?:thu|test|kiem tra) coi(?: bao dong)?"))return Cmd.BEEP;
        return null;
    }
    private static void check(String phrase,Cmd expected){
        Cmd actual=parse(phrase);
        if(actual!=expected)throw new AssertionError("Input: "+phrase+" expected="+expected+" actual="+actual);
    }
    // Host JVM test, run by the APK build before compilation against Android.
    public static void main(String[] args){
        check("Bật quạt số một",Cmd.FAN1_ON);
        check("tắt quạt 1",Cmd.FAN1_OFF);
        check("Hi Andy, hãy mở quạt thứ hai nhé!",Cmd.FAN2_ON);
        check("Tắt quạt số 2 giúp tôi",Cmd.FAN2_OFF);
        check("Bật máy bơm nước",Cmd.PUMP_ON);
        check("dừng bơm",Cmd.PUMP_OFF);
        check("Mở cửa mô hình",Cmd.DOOR_OPEN);
        check("đóng cửa đi",Cmd.DOOR_CLOSE);
        check("tắt hết thiết bị",Cmd.ALL_OFF);
        check("thử còi báo động",Cmd.BEEP);
        check("không bật máy bơm",null);
        check("đừng mở cửa",null);
        check("bật quạt",null);
        check("bật quạt một và quạt hai",null);
        check("bật quạt 1 nhưng tắt quạt 2",null);
        check("mở cửa không",null);
        check("mở cửa';alert(1)//",null);
        check("cấp quyền servo",null);
        check("cho phép bơm tự động",null);
        check("tắt báo cháy",null);
        check("",null);
        check(null,null);
        System.out.println("PASS: 22 Vietnamese voice-command cases, including ambiguous and negated input.");
    }
}

"""Offline public-cover normalization tests, no HTTP or media requests."""
from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parent))
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from bili import COVER_HOSTS,cover_url,video_row
from real_stream_probe import media_url

class CoverTests(unittest.TestCase):
    def test_observed_http_and_protocol_relative_images_become_https(self):
        for host in sorted(COVER_HOSTS):
            for prefix in ('http://','https://','//'):
                original=prefix+host+'/bfs/archive/0123456789abcdef.jpg'
                self.assertEqual(cover_url(original),'https://'+host+'/bfs/archive/0123456789abcdef.jpg')

    def test_standard_explicit_ports_and_host_case_are_canonicalized(self):
        for raw in ('http://i1.hdslb.com:80/bfs/archive/a.jpg',
                    'https://i1.hdslb.com:443/bfs/archive/a.jpg',
                    'HTTPS://I1.HDSLB.COM/bfs/archive/a.jpg'):
            self.assertEqual(cover_url(raw),'https://i1.hdslb.com/bfs/archive/a.jpg')

    def test_only_static_bfs_image_paths_are_returned(self):
        for suffix in ('jpg','jpeg','png','webp','JPG'):
            url='https://i0.hdslb.com/bfs/archive/sub-dir/image_1.'+suffix
            self.assertEqual(cover_url(url),url)
        for path in ('/api/image.jpg','/bfs/archive/../image.jpg','/bfs/./image.jpg',
                     '/bfs/archive/image.svg','/bfs/archive/image.jpg@128w_72h_1c.jpg',
                     '/bfs/archive/image.jpg/other','/bfs/archive/%2e%2e/image.jpg'):
            with self.subTest(path=path):self.assertEqual(cover_url('https://i0.hdslb.com'+path),'')

    def test_host_port_scheme_userinfo_and_redirect_like_values_rejected(self):
        for url in ('https://i0.hdslb.com.evil.invalid/bfs/archive/a.jpg',
                    'https://evil.hdslb.com/bfs/archive/a.jpg','https://hdslb.com/bfs/archive/a.jpg',
                    'https://127.0.0.1/bfs/archive/a.jpg','http://localhost/bfs/archive/a.jpg',
                    'https://i0.hdslb.com:80/bfs/archive/a.jpg','http://i0.hdslb.com:443/bfs/archive/a.jpg',
                    'https://i0.hdslb.com:8082/bfs/archive/a.jpg','https://i0.hdslb.com:bad/bfs/archive/a.jpg',
                    'https://user:pass@i0.hdslb.com/bfs/archive/a.jpg','https://@i0.hdslb.com/bfs/archive/a.jpg',
                    'ftp://i0.hdslb.com/bfs/archive/a.jpg','file:///bfs/archive/a.jpg',
                    'https://i0.hdslb.com./bfs/archive/a.jpg','https://i0.hdslb.com\\@evil.invalid/bfs/a.jpg'):
            with self.subTest(url=url):self.assertEqual(cover_url(url),'')

    def test_bad_types_controls_queries_fragments_and_lengths_stay_placeholder(self):
        for value in (None,False,1,[],{},b'https://i0.hdslb.com/bfs/a.jpg','',
                      ' https://i0.hdslb.com/bfs/a.jpg','https://i0.hdslb.com/bfs/a.jpg\n',
                      'https://i0.hdslb.com/bfs/中.jpg','https://i0.hdslb.com/bfs/a.jpg?',
                      'https://i0.hdslb.com/bfs/a.jpg?token=synthetic','https://i0.hdslb.com/bfs/a.jpg#',
                      'https://i0.hdslb.com/bfs/a\x00.jpg','https://i0.hdslb.com/bfs/a\x7f.jpg',
                      'https://i0.hdslb.com/bfs/'+('a'*1024)+'.jpg'):
            with self.subTest(value=value):self.assertEqual(cover_url(value),'')

    def test_video_row_fixes_pic_and_cover_without_changing_other_fields(self):
        raw={'bvid':'BV13x41117TL','cid':1,'title':'<em>测试</em>','owner':{'name':'作者'},'duration':30}
        no_cover=video_row(raw)
        for key in ('pic','cover'):
            row=video_row({**raw,key:'http://i2.hdslb.com/bfs/archive/a.jpg'})
            self.assertEqual(row.pop('cover'),'https://i2.hdslb.com/bfs/archive/a.jpg')
            self.assertEqual(row,{k:v for k,v in no_cover.items() if k!='cover'})

    def test_cover_normalization_does_not_relax_media_source_allowlist(self):
        with self.assertRaises(ValueError):media_url('http://i0.hdslb.com/bfs/archive/a.jpg')
        with self.assertRaises(ValueError):media_url('https://i0.hdslb.com/bfs/archive/a.jpg')
        with self.assertRaises(ValueError):media_url('https://x.mcdn.bilivideo.cn:8082/video')

if __name__=='__main__':unittest.main(verbosity=2)
